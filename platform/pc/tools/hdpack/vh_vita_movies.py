#!/usr/bin/env python3
"""Convert movies from a local raw USA disc to H.264 for Vita decoder testing."""
import argparse
import hashlib
import json
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path
from fractions import Fraction
from contextlib import contextmanager

from vh_hdpack_videos import NAME_TO_SECTOR

RAW_SECTOR = 2352
DATA_SECTOR = 2048
DATA_OFFSET = 24
BOOT_SHA256 = "351daaf337cdfd4c00e8abde694f6d0dcbc8b3dcd5e69a411f6d30b8446dfbb4"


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


@contextmanager
def verified_disc(path):
    size = path.stat().st_size
    if size <= RAW_SECTOR * 16 or size % RAW_SECTOR:
        raise ValueError("Select a complete raw 2352-byte-sector Vandal Hearts USA BIN.")
    with path.open("rb") as disc:
        sectors = size // RAW_SECTOR
        pvd = read_data_sector(disc, 16)
        if pvd[:7] != b"\x01CD001\x01" or not 998 <= struct.unpack_from("<I", pvd, 80)[0] <= sectors:
            raise ValueError("The BIN is not a complete raw Mode 2 disc image.")
        exe = hashlib.sha256()
        for lba in range(23, 998):
            exe.update(read_data_sector(disc, lba))
        if exe.hexdigest() != BOOT_SHA256:
            raise ValueError("Unsupported disc. Select your original USA SLUS-00447 BIN.")
        yield disc, movie_extents(disc, sectors)


def run_tool(command):
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    if result.returncode:
        detail = result.stderr.decode("utf-8", errors="replace").strip()
        raise ValueError(detail or f"{Path(command[0]).name} exited with code {result.returncode}")
    return result.stdout


def probe_video(ffprobe, path, raw=False):
    command = [ffprobe, "-v", "error", "-count_packets", "-show_streams", "-of", "json"]
    if raw:
        command.extend(["-f", "psxstr"])
    streams = json.loads(run_tool([*command, str(path)]))["streams"]
    videos = [stream for stream in streams if stream["codec_type"] == "video"]
    if len(videos) != 1 or (not raw and len(streams) != 1):
        raise ValueError(f"{path.name}: expected one video stream and no replacement audio")
    return videos[0]


def convert(disc, extent, ffmpeg, ffprobe, target, verify_only):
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
        original = probe_video(ffprobe, source, raw=True)
        if verify_only:
            encoded = target
        else:
            # Preserve the STR cadence and independent video tail. Convert
            # full-range MDEC samples to limited-range YUV for Vita's CSC.
            run_tool([
                ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-xerror",
                "-f", "psxstr", "-i", str(source), "-map", "0:v:0", "-an",
                "-c:v", "libx264", "-profile:v", "baseline", "-level:v", "3.0",
                "-vf", "scale=in_range=auto:out_range=tv,format=yuv420p",
                "-color_range", "tv", "-colorspace", "smpte170m",
                "-fps_mode", "passthrough", "-movflags", "+faststart",
                str(encoded),
            ])
        video = probe_video(ffprobe, encoded)
        fps = Fraction(video["avg_frame_rate"])
        frames = int(video["nb_read_packets"])
        duration = Fraction(video["duration_ts"]) * Fraction(video["time_base"])
        if (video["codec_name"] != "h264" or video["profile"] != "Constrained Baseline"
                or video["level"] != 30 or video["pix_fmt"] != "yuv420p"
                or video.get("color_range") != "tv" or Fraction(video["start_time"]) != 0
                or video["width"] != 320 or video["height"] != 240
                or video["width"] != original["width"] or video["height"] != original["height"]
                or fps != Fraction(original["r_frame_rate"]) or fps != 15
                or frames != int(original["nb_read_packets"]) or duration != frames / fps):
            raise ValueError(f"{target.name}: H.264 output does not match the original STR timing or Vita format")
        digest = hashlib.sha256(encoded.read_bytes()).hexdigest()
        if not verify_only:
            encoded.replace(target)
        return {
            "lba": lba, "filename": target.name,
            "width": video["width"], "height": video["height"],
            "frames": frames, "frame_rate": str(fps), "duration_seconds": float(duration),
            "source_pixel_format": original["pix_fmt"], "color_range": video["color_range"],
            "sha256": digest,
        }


def save_manifest(disc, out, manifest):
    report = out / "manifest.json"
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=out, delete=False) as output:
        temporary = Path(output.name)
        json.dump({"format": 1, "disc": disc.name, "audio": "original XA", "movies": manifest},
                  output, indent=2)
        output.write("\n")
    try:
        temporary.replace(report)
    finally:
        temporary.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("disc", type=Path, help="raw USA BIN image")
    parser.add_argument("--out", type=Path, required=True, help="local output directory")
    parser.add_argument("--movie", action="append", choices=sorted(NAME_TO_SECTOR),
                        help="convert only the named movie (repeatable)")
    parser.add_argument("--ffmpeg", default="ffmpeg", help="FFmpeg executable with psxstr and libx264")
    parser.add_argument("--ffprobe", default="ffprobe", help="FFprobe executable")
    parser.add_argument("--verify-only", action="store_true", help="verify existing assets without re-encoding")
    args = parser.parse_args()
    ffmpeg = shutil.which(args.ffmpeg)
    ffprobe = shutil.which(args.ffprobe)
    if not ffmpeg and not args.verify_only:
        parser.error(f"FFmpeg executable not found: {args.ffmpeg}")
    if not ffprobe:
        parser.error(f"FFprobe executable not found: {args.ffprobe}")
    try:
        with verified_disc(args.disc) as (disc, movies):
            args.out.mkdir(parents=True, exist_ok=True)
            manifest = []
            for name in args.movie or sorted(movies, key=NAME_TO_SECTOR.get):
                target = args.out / f"{NAME_TO_SECTOR[name]:x}.mp4"
                manifest.append({"movie": name, **convert(disc, movies[name], ffmpeg, ffprobe, target, args.verify_only)})
                print(f"{name} -> {target}")
            # A single-movie smoke check must not replace the full manifest.
            if not args.movie:
                save_manifest(args.disc, args.out, manifest)
    except (OSError, ValueError, KeyError) as exc:
        parser.exit(1, f"{exc}\n")


if __name__ == "__main__":
    main()
