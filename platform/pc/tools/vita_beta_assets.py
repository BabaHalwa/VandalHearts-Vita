"""Generate plain LiveArea placeholders without game artwork."""
import struct
import sys
import zlib
from pathlib import Path


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def solid(path, width, height, rgb):
    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 3, 0, 0, 0))
        + chunk(b"PLTE", bytes(rgb))
        + chunk(b"IDAT", zlib.compress(bytes((width + 1) * height)))
        + chunk(b"IEND", b"")
    )


out = Path(sys.argv[1])
solid(out / "icon0.png", 128, 128, (34, 45, 68))
solid(out / "bg.png", 840, 500, (20, 28, 43))
solid(out / "startup.png", 280, 158, (53, 70, 100))
(out / "template.xml").write_text(
    '<?xml version="1.0" encoding="utf-8"?>\n'
    '<livearea style="a1">\n'
    '  <livearea-background><image>bg.png</image></livearea-background>\n'
    '  <gate><startup-image>startup.png</startup-image></gate>\n'
    '</livearea>\n', encoding="utf-8")
