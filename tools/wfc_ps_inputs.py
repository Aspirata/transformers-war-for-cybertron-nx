"""Generate a Switch renderer include with exact first-use pixel shader input masks."""
import argparse
from pathlib import Path
import tempfile

from wfc_shader_cache import read_pack, run


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pack", type=Path, action="append", required=True)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    programs = {code for pack in args.pack for stage, code in read_pack(pack) if stage == "frag"}
    if not programs:
        parser.error("No pixel shader programs found")
    masks = {}
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "pixel.spv"
        for code in programs:
            path.write_bytes(code)
            key, mask = map(int, run([args.host, "ps-inputs", path]).split())
            if key in masks:
                raise ValueError(f"Different SPIR-V modules share fingerprint {key:016x}")
            masks[key] = mask
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(mode="w", dir=args.output.parent, delete=False,
                                     encoding="ascii", newline="\n") as out:
        for key, mask in sorted(masks.items()):
            out.write(f"  {{0x{key:016x}ULL, 0x{mask:08x}u}},\n")
    Path(out.name).replace(args.output)
    print(f"Generated {len(masks)} pixel shader input masks")


if __name__ == "__main__":
    main()
