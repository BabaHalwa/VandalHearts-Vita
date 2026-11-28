#!/usr/bin/env python3
"""Convert movies from a local raw USA disc to H.264 for Vita decoder testing."""
import argparse
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

from vh_hdpack_videos import NAME_TO_SECTOR

RAW_SECTOR = 2352
DATA_SECTOR = 2048
DATA_OFFSET = 24


def read_data_sector(disc, lba):
    disc.seek(lba * RAW_SECTOR + DATA_OFFSET)
    data = disc.read(DATA_SECTOR)
    if len(data) != DATA_SECTOR:
        raise ValueError("truncated ISO9660 directory")
    return data


def directory_record(data, offset):
    length = data[offset]
    if length < 34 or offset + length > len(data):
        raise ValueError("invalid ISO9660 directory record")
    name_length = data[offset + 32]
    if name_length > length - 33:
        raise ValueError("invalid ISO9660 filename")
    lba = struct.unpack_from("<I", data, offset + 2)[0]
    size = struct.unpack_from("<I", data, offset + 10)[0]
    return lba, size, data[offset + 25], data[offset + 33:offset + 33 + name_length]


def movie_extents(disc, sectors):
    pvd = read_data_sector(disc, 16)
    if pvd[:7] != b"\x01CD001\x01":
        raise ValueError("expected a raw 2352-byte/sector USA BIN")
    root_lba, root_size, _, _ = directory_record(pvd, 156)
    pending = [(root_lba, root_size)]
    visited = set()
    movies = {}
    while pending:
        lba, size = pending.pop()
        count = (size + DATA_SECTOR - 1) // DATA_SECTOR
        if not count or lba + count > sectors:
            raise ValueError("directory outside the disc image")
        if lba in visited:
            continue
        visited.add(lba)
        for block in range(count):
            data = read_data_sector(disc, lba + block)
            offset = 0
            while offset < DATA_SECTOR and data[offset]:
                extent, length, flags, name = directory_record(data, offset)
                offset += data[offset]
                if name in (b"\x00", b"\x01"):
                    continue
                if flags & 2:
                    pending.append((extent, length))
                    continue
                stem_bytes, _, extension = name.split(b";", 1)[0].upper().partition(b".")
                if extension != b"STR":
                    continue
                stem = stem_bytes.decode("ascii")
                if stem in NAME_TO_SECTOR:
                    if extent != NAME_TO_SECTOR[stem] or flags & 0x80:
                        raise ValueError(f"{stem}: unexpected USA movie extent")
                    count_sectors = (length + DATA_SECTOR - 1) // DATA_SECTOR
                    if not count_sectors or extent + count_sectors > sectors:
                        raise ValueError(f"{stem}: movie outside the disc image")
                    movies[stem] = (extent, count_sectors)
    if movies.keys() != NAME_TO_SECTOR.keys():
        raise ValueError("disc directory does not match the USA movie table")
    return movies


def convert(disc, extent, ffmpeg, target):
    lba, count = extent
    # Preserve 2352-byte sectors, including the XA subheaders and interleaving.
    with tempfile.TemporaryDirectory(dir=target.parent) as folder:
        source = Path(folder, "movie.str")
        encoded = Path(folder, "movie.mp4")
        disc.seek(lba * RAW_SECTOR)
        with source.open("wb") as raw:
            for first in range(0, count, 128):
                length = min(128, count - first) * RAW_SECTOR
                data = disc.read(length)
                if len(data) != length:
                    raise ValueError("truncated STR extent")
                raw.write(data)
        # The game streams its own XA. Keep the STR video cadence and avoid
        # trimming its tail to the audio duration.
        subprocess.run([
            ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-xerror",
            "-f", "psxstr", "-i", str(source), "-map", "0:v:0", "-an",
            "-c:v", "libx264", "-profile:v", "baseline", "-level:v", "3.0",
            "-vf", "scale=in_range=auto:out_range=tv,format=yuv420p", "-color_range", "tv",
            "-fps_mode", "passthrough", "-movflags", "+faststart",
            str(encoded),
        ], check=True)
        encoded.replace(target)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("disc", type=Path, help="raw USA BIN image")
    parser.add_argument("--out", type=Path, required=True, help="local output directory")
    parser.add_argument("--movie", action="append", choices=sorted(NAME_TO_SECTOR),
                        help="convert only the named movie (repeatable)")
    parser.add_argument("--ffmpeg", default="ffmpeg", help="FFmpeg executable with psxstr and libx264")
    args = parser.parse_args()
    ffmpeg = shutil.which(args.ffmpeg)
    if not ffmpeg:
        parser.error(f"FFmpeg executable not found: {args.ffmpeg}")
    try:
        size = args.disc.stat().st_size
        if size <= RAW_SECTOR * 16 or size % RAW_SECTOR:
            raise ValueError("expected a complete raw 2352-byte/sector BIN")
        with args.disc.open("rb") as disc:
            movies = movie_extents(disc, size // RAW_SECTOR)
            args.out.mkdir(parents=True, exist_ok=True)
            for name in args.movie or sorted(movies, key=NAME_TO_SECTOR.get):
                target = args.out / f"{NAME_TO_SECTOR[name]:x}.mp4"
                convert(disc, movies[name], ffmpeg, target)
                print(f"{name} -> {target}")
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.exit(1, f"{exc}\n")


if __name__ == "__main__":
    main()
