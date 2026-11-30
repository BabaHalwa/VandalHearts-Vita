#!/usr/bin/env python3
"""Assemble the Vita port kit with a separately supplied game-source checkout."""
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
MIXED = ["platform/pc/src/" + name for name in ("libcd.c", "pc_balance.c", "pc_lang_font.c", "pc_raster.c")]


def digest(data):
    return hashlib.sha256(data).hexdigest()


def assemble(repo, work):
    raw = subprocess.check_output(["git", "-C", str(repo), "archive", UPSTREAM, "--",
                                   "src", "include", "symbol_addrs.txt", *MIXED])
    with tarfile.open(fileobj=io.BytesIO(raw)) as package:
        for item in package:
            if item.isdir():
                continue
            path = Path(item.name)
            if not item.isfile() or path.is_absolute() or ".." in path.parts:
                raise ValueError(f"Invalid source archive entry: {path}")
            target = work / path
            target.parent.mkdir(parents=True, exist_ok=True)
            with target.open("xb") as out:
                shutil.copyfileobj(package.extractfile(item), out)
    for change in json.loads((ROOT / "tools/vita_source_changes.json").read_text()):
        path = work / change["path"]
        original = path.read_bytes()
        if digest(original) != change["upstream_sha256"]:
            raise ValueError(f"Wrong input source revision for {change['path']}")
        baseline = original.splitlines(keepends=True)
        lines = baseline.copy()
        for start, end, content in reversed(change["edits"]):
            lines[start:end] = ([content.encode("utf-8")] if isinstance(content, str) else
                                [baseline[line] if isinstance(line, int) else line.encode("utf-8")
                                 for line in content])
        updated = b"".join(lines)
        if digest(updated) != change["vita_sha256"]:
            raise ValueError(f"Source reconstruction mismatch for {change['path']}")
        path.write_bytes(updated)
    for name, expected in json.loads((ROOT / "tools/vita_port_files.json").read_text()).items():
        source = ROOT / name
        data = source.read_bytes()
        if digest(data) != expected:
            raise ValueError(f"Port source checksum mismatch: {name}")
        target = work / name
        target.parent.mkdir(parents=True, exist_ok=True)
        with target.open("xb") as out:
            out.write(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game-source", required=True, type=Path)
    parser.add_argument("--work", required=True, type=Path)
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--livearea", type=Path, help="Optional local approved v0.2.0 LiveArea files")
    args = parser.parse_args()
    repo, work = args.game_source.resolve(), args.work.resolve()
    try:
        if args.jobs < 1 or any(work.is_relative_to(path) for path in (repo, ROOT)):
            raise ValueError("Choose a new work directory outside both source trees and a positive job count.")
        sdk = Path(os.environ["VITASDK"]).resolve()
        config = sdk / "share/vita.toolchain.cmake"
        if not config.is_file():
            raise ValueError("VITASDK must point to a VitaSDK installation.")
        work.mkdir(mode=0o700)
        project, build = work / "source", work / "build"
        assemble(repo, project)
        v020 = (project / "platform/pc/vita-v0.2.0-notice.txt").is_file()
        credit = project / "platform/pc/packaging/vita-beta/card_2.mp3"
        if v020 and credit.is_file():
            subprocess.run([sys.executable, str(ROOT / "tools/convert_vita_credit.py"),
                            str(credit), str(credit.with_name("card.wav"))], check=True)
        variant = ["-DVH_VITA_V020=ON" if v020 else "-DVH_VITA_PUBLIC_BETA=ON"]
        if args.livearea:
            if not v020:
                raise ValueError("Custom LiveArea input requires the v0.2.0 port kit.")
            variant.append("-DVH_V020_LIVEAREA_DIR=" + str(args.livearea.resolve()))
        subprocess.run(["cmake", "-S", str(project / "platform/pc"), "-B", str(build), "-G", "Ninja",
                        "-DCMAKE_TOOLCHAIN_FILE=" + str(config), *variant], check=True)
        subprocess.run(["cmake", "--build", str(build), "-j", str(args.jobs)], check=True)
        print(build / "VandalHearts.vpk")
    except (OSError, KeyError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Local build failed: {error}\n")


if __name__ == "__main__":
    main()
