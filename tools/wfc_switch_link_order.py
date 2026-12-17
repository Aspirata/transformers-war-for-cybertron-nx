"""Generate a GNU ld section order from a Switch stack log and its matching ELF."""

import argparse
from bisect import bisect_right
from collections import Counter
from pathlib import Path
import re
import subprocess


def guest_functions(nm, elf):
    listing = subprocess.run([nm, "-n", "-S", str(elf)], check=True, capture_output=True, text=True)
    functions = []
    for row in listing.stdout.splitlines():
        match = re.fullmatch(r"([0-9a-f]+) ([0-9a-f]+) [Tt] (__imp__sub_[0-9A-F]{8})", row)
        if match:
            start, size, name = match.groups()
            functions.append((int(start, 16), int(size, 16), name))
    return functions


def profile_samples(path):
    samples = Counter()
    heavy = False
    guest_thread = False
    count = 0
    for row in path.read_text(encoding="utf-8").splitlines():
        if row.startswith("===="):
            fps = re.search(r"juego ([0-9.]+) fps", row)
            heavy = fps is not None and 0 < float(fps[1]) < 22
            guest_thread = False
        elif row.startswith("-- hilo"):
            guest_thread = heavy and re.search(r'"(?:Main )?XThread[^"]*"', row) is not None
            count = 0
        elif guest_thread and (match := re.fullmatch(r"\s*(\d+) muestras,.*", row)):
            count = int(match[1])
        elif guest_thread and (match := re.fullmatch(r"\s*([0-9.]+)%\s+pc imagen\+0x([0-9a-fA-F]+)", row)):
            samples[int(match[2], 16)] += round(float(match[1]) * count / 100)
    return samples


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", type=Path)
    parser.add_argument("elf", type=Path, help="Unstripped ELF from the sampled Switch build")
    parser.add_argument("output", type=Path)
    parser.add_argument("--nm", required=True, help="Path to devkitA64's aarch64-none-elf-nm")
    args = parser.parse_args()

    functions = guest_functions(args.nm, args.elf)
    starts = [start for start, _, _ in functions]
    hits = Counter()
    sizes = {}
    for pc, count in profile_samples(args.profile).items():
        index = bisect_right(starts, pc) - 1
        if index >= 0:
            start, size, name = functions[index]
            if pc < start + size and count:
                hits[name] += count
                sizes[name] = size
    if not hits:
        parser.error("No sampled guest functions found. Check the stack sampler and matching ELF.")

    ordered = sorted(hits, key=lambda name: (-hits[name], name))[:64]
    # Section ordering prepends its matches to .text. Keep libnx startup at address zero.
    lines = [".text : {", "    KEEP(*(.crt0));"]
    lines.extend(f"    *(.text.{name});" for name in ordered)
    lines.append("}")
    args.output.write_text("\n".join(lines) + "\n", encoding="ascii")
    print(f"Ordered {len(ordered)} functions, {sum(sizes[name] for name in ordered):,} bytes in the profiled ELF, "
          f"{sum(hits[name] for name in ordered):,} / {hits.total():,} attributed guest samples")


if __name__ == "__main__":
    main()
