#!/usr/bin/env python3
"""Build GXM Fast locally with a matching, separately supplied source tree and USA disc."""
import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile

ROOT = Path(__file__).resolve().parents[1]
UPSTREAM = "14552fffa0e0b47e02b57592e274fc6e7a649923"
LOCAL_BACKEND_FILES = ("libcd.c", "pc_balance.c", "pc_lang_font.c", "pc_raster.c")
TOOLS = ROOT / "platform/pc/tools"
sys.path[:0] = [str(TOOLS), str(TOOLS / "hdpack")]
from validate_psx_exe import EXPECTED_SHA256, digest
from vh_vita_movies import DATA_SECTOR, RAW_SECTOR, directory_record, read_data_sector


def git(repo, *args):
    return subprocess.check_output(
        ["git", "--no-optional-locks", "-C", str(repo), *args]
    )


def extract_executable(disc_path, output):
    size = disc_path.stat().st_size
    if size <= RAW_SECTOR * 16 or size % RAW_SECTOR:
        raise ValueError("expected a complete raw 2352-byte-sector USA BIN")
    sectors = size // RAW_SECTOR
    matches = []
    with disc_path.open("rb") as disc:
        pvd = read_data_sector(disc, 16)
        if pvd[:7] != b"\x01CD001\x01":
            raise ValueError("expected an ISO9660 Mode 2 USA BIN")
        root, root_size, flags, _ = directory_record(pvd, 156)
        blocks = (root_size + DATA_SECTOR - 1) // DATA_SECTOR
        if not flags & 2 or not blocks or root + blocks > sectors:
            raise ValueError("invalid ISO9660 root extent")
        for index in range(blocks):
            sector = read_data_sector(disc, root + index)
            offset = 0
            limit = min(DATA_SECTOR, root_size - index * DATA_SECTOR)
            while offset < limit and sector[offset]:
                start, length, flags, name = directory_record(sector[:limit], offset)
                offset += sector[offset]
                if name.upper() == b"SLUS_004.47;1":
                    if flags & 0x82 or length != 1996800:
                        raise ValueError("unsupported SLUS_004.47 extent")
                    matches.append((start, length))
        if len(matches) != 1:
            raise ValueError("expected exactly one SLUS_004.47;1 at the disc root")
        start, length = matches[0]
        blocks = (length + DATA_SECTOR - 1) // DATA_SECTOR
        if start + blocks > sectors:
            raise ValueError("SLUS_004.47 extent exceeds the disc image")
        with output.open("xb") as target:
            for index in range(blocks):
                target.write(read_data_sector(disc, start + index)[:length])
                length -= DATA_SECTOR
    if digest(output, "sha256") != EXPECTED_SHA256:
        raise ValueError("the disc executable SHA-256 does not match the supported USA release")


def stage_game_source(repo, destination):
    paths = ["src", "include", "symbol_addrs.txt"]
    paths.extend("platform/pc/src/" + name for name in LOCAL_BACKEND_FILES)
    archive = git(repo, "archive", "--format=tar", UPSTREAM, "--", *paths)
    with tarfile.open(fileobj=io.BytesIO(archive), mode="r:") as source:
        for member in source:
            if member.isdir():
                continue
            path = Path(member.name)
            if (not member.isfile() or path.is_absolute() or ".." in path.parts
                    or path.suffix not in (".c", ".h", ".inc", ".s", ".txt")):
                raise ValueError(f"unexpected game source archive entry: {member.name}")
            target = destination / path
            target.parent.mkdir(parents=True, exist_ok=True)
            with source.extractfile(member) as entry, target.open("xb") as out:
                shutil.copyfileobj(entry, out)


def apply_vita_changes(staged):
    # Splice only the Vita-authored changes into the locally supplied sources.
    # Both hashes guard the line numbers and preserve the exact tested source.
    changes = json.loads((ROOT / "tools/vita_source_changes.json").read_text())
    for change in changes:
        path = staged / change["path"]
        upstream = path.read_bytes()
        if hashlib.sha256(upstream).hexdigest() != change["upstream_sha256"]:
            raise ValueError(f"upstream source does not match the pinned version: {change['path']}")
        lines = upstream.splitlines(keepends=True)
        for start, end, replacement in reversed(change["edits"]):
            lines[start:end] = [replacement.encode("utf-8")]
        vita = b"".join(lines)
        if hashlib.sha256(vita).hexdigest() != change["vita_sha256"]:
            raise ValueError(f"unexpected Vita source reconstruction: {change['path']}")
        path.write_bytes(vita)


def stage_port(destination):
    # Only explicitly tracked source is copied from the publication checkout.
    for name in git(ROOT, "ls-files", "-z", "--", "platform/pc").split(b"\0"):
        if not name:
            continue
        path = Path(os.fsdecode(name))
        source = ROOT / path
        if not source.is_file() or source.is_symlink():
            raise ValueError(f"invalid port file: {path}")
        target = destination / path
        target.parent.mkdir(parents=True, exist_ok=True)
        with source.open("rb") as entry, target.open("xb") as out:
            shutil.copyfileobj(entry, out)
        shutil.copymode(source, target)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game-source", type=Path, required=True,
                        help="local Git repository containing the pinned PC-port source revision")
    parser.add_argument("--disc", type=Path, required=True, help="your raw USA disc BIN")
    parser.add_argument("--krom", type=Path, required=True, help="your PS1 BIOS or KROMDAT.BIN")
    parser.add_argument("--work", type=Path, required=True,
                        help="new directory outside the source checkouts for private build output")
    parser.add_argument("--target", choices=("vita", "desktop"), default="vita")
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    game_source, disc, krom, work = (value.resolve() for value in
                                     (args.game_source, args.disc, args.krom, args.work))
    try:
        for source in (ROOT, game_source):
            if work == source or source in work.parents:
                raise ValueError("the build directory must be outside both source checkouts")
        if args.jobs < 1 or not disc.is_file() or not krom.is_file():
            raise ValueError("provide existing disc and font inputs and a positive job count")
        git(game_source, "cat-file", "-e", UPSTREAM + "^{commit}")
        env = os.environ.copy()
        options = []
        if args.target == "vita":
            sdk = Path(env.get("VITASDK", "/usr/local/vitasdk")).resolve()
            toolchain = sdk / "share/vita.toolchain.cmake"
            if not toolchain.is_file():
                raise ValueError("set VITASDK to a VitaSDK installation")
            env.update(VITASDK=str(sdk), PATH=str(sdk / "bin") + os.pathsep + env["PATH"])
            options = ["-DCMAKE_TOOLCHAIN_FILE=" + str(toolchain), "-DVH_VITA_DIAGNOSTICS=ON"]
        else:
            options = ["-DVH_WEBP=OFF", "-DVH_HDVIDEO=OFF", "-DCMAKE_BUILD_TYPE=Release"]
        work.mkdir(mode=0o700)
        staged = work / "source"
        exe = work / "SLUS_004.47"
        extract_executable(disc, exe)
        stage_game_source(game_source, staged)
        apply_vita_changes(staged)
        stage_port(staged)
        build = work / "build"
        subprocess.run(["cmake", "-S", str(staged / "platform/pc"), "-B", str(build), "-G", "Ninja",
                        "-DVH_PSX_EXE=" + str(exe), "-DVH_KROM_SOURCE=" + str(krom), *options],
                       env=env, check=True)
        subprocess.run(["cmake", "--build", str(build), "--parallel", str(args.jobs)],
                       env=env, check=True)
        print(build / ("VandalHearts-GXM-Fast.vpk" if args.target == "vita" else "vandalhearts_pc"))
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Local build failed: {error}\n")


if __name__ == "__main__":
    main()
