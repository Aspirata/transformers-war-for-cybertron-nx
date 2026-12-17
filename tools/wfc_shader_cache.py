"""Compile indexed WFC offline shaders. Use a separate work directory per concurrent invocation."""
import argparse
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
import hashlib
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import zlib

PACK_RECORD = struct.Struct("<7IQ")
HEADER = struct.Struct("<4sIII")
RECORD = struct.Struct("<QIIQII")
# Default ReXGlue draw settings and AtributoDe's R11G11B10 input bit.
DEFAULT_DRAW_SPEC = (1 << 9) | (1 << 15)
PACKED_VERTEX_SPEC = 1


def read_pack(path):
    data = path.read_bytes()
    if data[:8] != b"WFCS\1\0\0\0":
        raise ValueError(f"Invalid WFCS header in {path}")
    pos = 8
    while pos < len(data):
        pixel, guest, words, elements, samplers, outputs, kills, key = PACK_RECORD.unpack_from(data, pos)
        start = pos + PACK_RECORD.size + 4 * (elements + samplers + guest)
        pos = start + words * 4
        if pixel > 1 or not guest or words < 5 or pos > len(data) or data[start:start+4] != b"\x03\x02\x23\x07":
            raise ValueError(f"Invalid WFCS entry {key:016x}")
        yield ("frag" if pixel else "vert"), data[start:pos]


def check_dksh(data, stage):
    if len(data) < 48 or data[:4] != b"DKSH":
        raise ValueError("Invalid DKSH magic or size")
    header, control, code, offset, count = struct.unpack_from("<5I", data, 4)
    if not (24 <= header <= offset <= control - 24 and code and control + code == len(data) and count == 1):
        raise ValueError("Invalid DKSH program layout")
    if struct.unpack_from("<I", data, offset)[0] != int(stage == "frag"):
        raise ValueError("Incorrect DKSH stage")


def run(argv):
    result = subprocess.run(argv, capture_output=True, text=True, errors="replace")
    if result.returncode:
        raise RuntimeError(f"{argv}: {result.stdout} {result.stderr}")
    return result.stdout


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def state_pairs(stage, mask, observed, stage_states, all_alpha):
    variants = set(observed)
    variants.update(stage_states.get(stage, ()))
    for base in (0, DEFAULT_DRAW_SPEC, PACKED_VERTEX_SPEC, DEFAULT_DRAW_SPEC | PACKED_VERTEX_SPEC):
        if stage == "vert":
            variants.add((base, 0xffffffff))
            continue
        variants.update((base | gamma, 0) for gamma in (0, 0x400))
        if all_alpha:
            variants.update((base | gamma | 2 | (compare << 16), 0)
                            for gamma in (0, 0x400) for compare in range(7))
    return sorted({(spec & mask, variant) for spec, variant in variants if stage == "vert" or not (variant & 0xfe)})


def write_index(destination, entries):
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=destination.parent, delete=False) as out:
        temp = Path(out.name)
        out.write(HEADER.pack(b"WFDK", 1, len(entries), RECORD.size))
        out.seek(HEADER.size + RECORD.size * len(entries))
        offsets = {}
        index = bytearray()
        for key, (path, stage) in sorted(entries.items()):
            binary = path.read_bytes()
            check_dksh(binary, stage)
            sha = hashlib.sha256(binary).digest()
            if sha not in offsets:
                offsets[sha] = out.tell()
                out.write(binary)
            index.extend(RECORD.pack(*key, offsets[sha], len(binary), zlib.crc32(binary)))
        out.seek(HEADER.size)
        out.write(index)
    try:
        with temp.open("rb") as file:
            if file.read(HEADER.size) != HEADER.pack(b"WFDK", 1, len(entries), RECORD.size):
                raise ValueError("Invalid WFDK readback")
            records = file.read(len(index))
            for record, expected in zip(RECORD.iter_unpack(records), sorted(entries)):
                *key, offset, length, crc = record
                file.seek(offset)
                payload = file.read(length)
                if tuple(key) != expected or len(payload) != length or zlib.crc32(payload) != crc:
                    raise ValueError("WFDK index/payload readback failed")
        temp.replace(destination)
    finally:
        temp.unlink(missing_ok=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--pack", type=Path, action="append", required=True)
    p.add_argument("--host", type=Path, required=True)
    p.add_argument("--uam", type=Path, required=True)
    p.add_argument("--work", type=Path, required=True)
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--observed", type=Path, action="append", default=[], help="SDK NFDK cache (keys only)")
    p.add_argument("--run-log", type=Path, action="append", default=[],
                   help="Cover logged synchronous states across their stage (runtime shader numbers are transient)")
    p.add_argument("--all-alpha", action="store_true", help="Include all seven conditional compare modes with gamma on/off")
    p.add_argument("--jobs", type=int, choices=range(1, 9), default=6)
    args = p.parse_args()
    work = args.work / (digest(args.host)[:16] + "-" + digest(args.uam)[:16])
    work.mkdir(parents=True, exist_ok=True)
    observed = defaultdict(set)
    for cache in args.observed:
        for line in run([args.host, "observed", cache]).splitlines():
            fingerprint, spec, variant = map(int, line.split())
            observed[fingerprint].add((spec, variant))
    states = defaultdict(set)
    for log in args.run_log:
        for fingerprint, spec, variant in re.findall(r"(?:PS|VS) ([0-9A-Fa-f]{16}) \(n\d+, espec ([0-9A-Fa-f]{8}), variante ([0-9A-Fa-f]+)\)", log.read_text(errors="replace")):
            observed[int(fingerprint, 16)].add((int(spec, 16), int(variant, 16)))
        for stage, spec, variant in re.findall(r"(PS|VS) n\d+ ([0-9A-Fa-f]{8}) ([0-9A-Fa-f]{8}) compilado", log.read_text(errors="replace")):
            states["vert" if stage == "VS" else "frag"].add((int(spec, 16), int(variant, 16)))
    programs = {}
    for pack in args.pack:
        for stage, code in read_pack(pack):
            programs[(hashlib.sha256(code).hexdigest(), stage)] = code
    def compile_program(item):
        (sha, stage), code = item
        spv = work / (sha + ".spv")
        spv.write_bytes(code)
        fingerprint, mask = map(int, run([args.host, "info", spv]).split())
        entries = {}
        for spec, variant in state_pairs(stage, mask, observed[fingerprint], states, args.all_alpha):
            key = fingerprint, spec, variant
            name = f"{sha}-{spec:08x}-{variant:08x}"
            glsl = work / (name + "." + stage)
            dksh = work / (name + ".dksh")
            if not dksh.exists():
                run([args.host, "translate", spv, stage, str(spec), str(variant), glsl])
                temporary = dksh.with_suffix(".partial")
                run([args.uam, "-s", stage, "-o", temporary, glsl])
                check_dksh(temporary.read_bytes(), stage)
                temporary.replace(dksh)
            entries[key] = dksh, stage
        return fingerprint, sha, entries
    entries, fingerprints = {}, {}
    print(f"Compiling {len(programs)} distinct modules with {args.jobs} workers", flush=True)
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for index, (fingerprint, sha, results) in enumerate(pool.map(compile_program, programs.items()), 1):
            if fingerprints.setdefault(fingerprint, sha) != sha:
                raise ValueError("SDK SPIR-V fingerprint collision")
            entries.update(results)
            if index % 100 == 0:
                print(f"{index}/{len(programs)} modules, {len(entries)} keys", flush=True)
    if not entries:
        raise ValueError("Cannot write empty cache")
    write_index(args.output, entries)
    unmatched = sum(len(keys) for h, keys in observed.items() if h not in fingerprints)
    omitted = sum(1 for h, pairs in observed.items() if h in fingerprints for spec, variant in pairs if (h, spec, variant) not in entries)
    print(f"Observed keys absent for matching modules (including obsolete variant flags): {omitted}")
    print(f"Verified {len(entries)} keys in {args.output}; {unmatched} observed keys belonged to other modules")


if __name__ == "__main__":
    main()
