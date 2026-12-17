"""Build a WFCS v1 shader bank from the verified Xbox 360 WFC disc dump."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import ctypes
from ctypes.util import find_library
import hashlib
from pathlib import Path
import re
import struct
import tempfile

from wfc_shaders import PACK_HEADER, translate

XEX_SHA256 = "107314b11111cef557b9bcee243b0a865c964f59cde99030c152265033934b22"
CONTAINER_TAG = re.compile(re.escape(bytes.fromhex("102a11")) + b"[\x00\x01]")
PACKAGE_TAG = re.compile(re.escape(bytes.fromhex("9e2a83c1")))


def load_library(path, name):
    location = str(path.resolve()) if path else find_library(name)
    if not location:
        raise ValueError(f"Supply the path to the {name} shared library.")
    return ctypes.CDLL(location)


def load_decoder(path):
    library = load_library(path, "lzo2")
    native = hasattr(library, "lzo1x_decompress_safe")
    func = library.lzo1x_decompress_safe if native else library.decompress_lzo
    func.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p,
                     ctypes.POINTER(ctypes.c_size_t)] + ([ctypes.c_void_p] if native else [])
    func.restype = ctypes.c_int

    def decode(data, size):
        dest = ctypes.create_string_buffer(size)
        actual = ctypes.c_size_t(size)
        status = func(data, len(data), dest, ctypes.byref(actual), *([None] if native else []))
        if status or actual.value != size:
            raise ValueError(f"LZO decoder returned {status} and {actual.value} bytes, expected {size}.")
        return dest.raw

    return decode


def load_hasher(path):
    library = load_library(path, "xxhash")
    func = getattr(library, "XXH3_64bits", None) or library.hash_program
    func.argtypes = [ctypes.c_char_p, ctypes.c_size_t]
    func.restype = ctypes.c_uint64
    return lambda data: func(data, len(data))


def regions(data, decode):
    yield data
    for match in PACKAGE_TAG.finditer(data):
        at = match.start()
        if at + 16 > len(data):
            continue
        block, packed, plain = struct.unpack_from(">3I", data, at + 4)
        if block != 0x20000 or not 0 < plain <= 0x10000000:
            continue
        count = (plain + block - 1) // block
        cursor = at + 16 + count * 8
        if cursor + packed > len(data):
            continue
        sizes = list(struct.iter_unpack(">2I", data[at + 16:cursor]))
        if sum(p for p, _ in sizes) != packed or any(
            not p or u != min(block, plain - i * block) for i, (p, u) in enumerate(sizes)
        ):
            continue
        expanded = bytearray()
        for stored, size in sizes:
            expanded.extend(decode(data[cursor:cursor + stored], size))
            cursor += stored
        yield expanded


def containers(data):
    for match in CONTAINER_TAG.finditer(data):
        at = match.start()
        if at < 4 or at + 36 > len(data):
            continue
        pixel = data[at + 3] == 0
        virtual, physical = struct.unpack_from(">2I", data, at + 4)
        header, = struct.unpack_from(">I", data, at + 24)
        framed, = struct.unpack_from(">I", data, at - 4)
        if (framed != virtual + physical or at + framed > len(data)
                or not 36 <= virtual <= 0x40000 or not 0 < physical <= 0x40000
                or not 36 <= header <= virtual - (32 if pixel else 36)):
            continue
        offset, size = struct.unpack_from(">2I", data, at + header)
        if not size or size % 12 or offset % 4 or offset + size > physical:
            continue
        start = at + virtual + offset
        elements = None
        if not pixel:
            skip, count = struct.unpack_from(">2I", data, at + header + 24)
            if count > 16:
                table = header + 36 + 4 * skip
                if count > 32 or table + count * 4 > virtual:
                    raise ValueError("Unsupported original vertex declaration.")
                elements = [(v & 4095, v >> 12 & 15, v >> 16 & 15)
                            for v, in struct.iter_unpack(">I", data[at + table:at + table + count * 4])]
        yield pixel, bytes(data[start:start + size]), elements


def build(args, work):
    if hashlib.sha256((args.extracted / "default.xex").read_bytes()).hexdigest() != XEX_SHA256:
        raise ValueError("Unrecognized default.xex revision.")
    decode = load_decoder(args.lzo)
    hash_code = load_hasher(args.xxhash)
    programs = {}
    for path in sorted((args.extracted / "TransGame" / "CookedXenon").glob("*.xxx")):
        for region in regions(path.read_bytes(), decode):
            for pixel, code, elements in containers(region):
                key = pixel, hash_code(code)
                if programs.setdefault(key, (code, elements)) != (code, elements):
                    raise ValueError(f"Conflicting program or vertex declaration in {path} for {key}.")
    totals = [sum(stage == pixel for stage, _ in programs) for pixel in (False, True)]
    if totals != [345, 3228]:
        raise ValueError(f"Incomplete or unexpected disc inventory: {totals}.")
    print(f"Extracted {sum(totals)} shaders.", flush=True)
    ordered = sorted(programs)
    batch_size = (len(ordered) + args.jobs - 1) // args.jobs

    def compile_batch(start):
        folder = work / f"batch-{start}"
        folder.mkdir()
        batch_args = argparse.Namespace(**vars(args))
        batch_args.output = folder / "bank.bin"
        translate(batch_args, folder, {k: programs[k] for k in ordered[start:start + batch_size]})
        return batch_args.output

    with ThreadPoolExecutor(max_workers=args.jobs) as executor:
        shards = list(executor.map(compile_batch, range(0, len(ordered), batch_size)))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=args.output.parent, delete=False) as output:
        temporary = Path(output.name)
    try:
        with temporary.open("wb") as output:
            output.write(PACK_HEADER)
            for shard in shards:
                output.write(shard.read_bytes()[len(PACK_HEADER):])
        temporary.replace(args.output)
    finally:
        temporary.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("extracted", type=Path, help="Disc root containing default.xex and TransGame")
    parser.add_argument("output", type=Path)
    for option in ("translator", "common", "dxc"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--lzo", type=Path, help="liblzo2 or WFC decompress_lzo probe shared library")
    parser.add_argument("--xxhash", type=Path, help="libxxhash or WFC hash_program probe shared library")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--work-dir", type=Path, help="Keep intermediate shaders in a new directory")
    args = parser.parse_args()
    if not 1 <= args.jobs <= 32:
        parser.error("--jobs must be between 1 and 32")
    try:
        if args.work_dir:
            args.work_dir.mkdir(parents=True)
            build(args, args.work_dir.resolve())
        else:
            with tempfile.TemporaryDirectory(prefix="wfc-disc-shaders-") as work:
                build(args, Path(work))
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
