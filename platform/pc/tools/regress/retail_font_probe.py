#!/usr/bin/env python3
"""Evaluate an unshipped GNU Unifont HEX file against the local exact US font."""
import argparse
import gzip
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("unifont", type=Path)
    parser.add_argument("original", type=Path, help="local compatible BIOS or KROMDAT")
    args = parser.parse_args()
    runs = ((0x8140, 0x817C, 0), (0x8194, 0x8194, 65),
            (0x824F, 0x8258, 147), (0x8260, 0x8279, 157), (0x8281, 0x829A, 183))
    with gzip.open(args.unifont, "rt", encoding="ascii") as source:
        font = {int(code, 16): bytes.fromhex(bits)
                for code, bits in (line.strip().split(":") for line in source if ":" in line)}
    original = args.original.read_bytes()
    if len(original) == 512 * 1024:
        original = original[0x66000:]
    total = equal = clipped = 0
    for first, last, base in runs:
        for code in range(first, last + 1):
            char = code.to_bytes(2, "big").decode("shift_jis")
            glyph = font[ord(char)]
            assert len(glyph) in (16, 32), f"unexpected glyph width for {code:#06x}"
            width = len(glyph) // 16
            # Fit the fixed-width engine canvas. Report the cost of removing the bottom row.
            values = [int.from_bytes(glyph[y * width:(y + 1) * width], "big") for y in range(16)]
            clipped += bool(values[-1])
            if width == 1:
                values = [value << 4 for value in values]
            candidate = b"".join(value.to_bytes(2, "big") for value in values[:15])
            start = (base + code - first) * 30
            equal += candidate == original[start:start + 30]
            total += 1
    print(f"Covered all {total} US lookup codes; {equal} bit-identical, {total - equal} differ, "
          f"{clipped} use the discarded bottom row. Original data remains the exact rendering path.")


if __name__ == "__main__":
    main()
