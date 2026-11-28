#!/usr/bin/env python3
"""Write a synthetic VHT1 trace for ordered PS1 translucent effects."""

import argparse
import struct
from pathlib import Path


def record(op, a=b"", b=b""):
    return op + struct.pack("<I", len(a)) + a + struct.pack("<I", len(b)) + b


def rect(x, y, width, height):
    return struct.pack("<4h", x, y, width, height)


def textured(verts, abr, rgb):
    header = struct.pack("<I4B", 0, *rgb, 0x82)
    words = (40, 8 | (abr << 5), 0, 0)
    vertices = b"".join(struct.pack("<hhBBH", *v, word) for v, word in zip(verts, words))
    return record(b"P", struct.pack("<I", 2), header + vertices)


def make_trace():
    env = struct.pack("<11h6B16I", 0, 16, 320, 240, 0, 16, *([0] * 27))
    atlas = struct.pack("<64H", *([0x3210, 0x1032] * 32))
    clut = struct.pack("<4H", 0, 0x001f, 0x8000, 0xd7e8)
    out = bytearray(b"VHT1")
    out += record(b"E", b"", env)
    out += record(b"L", rect(512, 0, 8, 8), atlas)
    out += record(b"L", rect(640, 0, 4, 1), clut)
    for abr in range(4):
        out += record(b"C", rect(0, 16, 320, 240), bytes((40, 64, 112)))
        out += textured(((0, -2, 0, 0), (12, 1, 11, 2),
                         (-3, 8, 1, 7), (10, 11, 11, 7)), abr, (128, 128, 128))
        out += textured(((3, 1, 0, 0), (16, 6, 11, 0),
                         (2, 12, 1, 6), (3, 1, 6, 2)), abr, (128, 112, 96))
        header = struct.pack("<I4B", 0, 224, 80, 32, 1)
        out += record(b"P", struct.pack("<I", 1),
                      header + struct.pack("<8h", 4, 3, 7, 3, 4, 7, 7, 7))
        out += textured(((3, 4, 0, 0), (6, 4, 4, 0),
                         (8, 4, 8, 0), (17, 4, 12, 0)), abr, (64, 128, 128))
        out += textured(((5, 5, 3, 0), (16, 7, 11, 1),
                         (5, 8, 3, 5), (15, 12, 11, 6)), abr, (128, 128, 128))
        out += record(b"Z")
    return out


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.write_bytes(make_trace())
