#!/usr/bin/env python3
"""Compare a Vita smoke dump with independent software replay of the same local trace."""
import argparse
from array import array
from collections import Counter
import os
from pathlib import Path
import struct
import subprocess
import sys
import zlib

WIDTH, HEIGHT = 1024, 512
PAGE_WIDTH, PAGE_HEIGHT = 320, 240
VRAM_BYTES = WIDTH * HEIGHT * 2
PAGE_BYTES = PAGE_WIDTH * PAGE_HEIGHT * 4
RECORD = struct.Struct("<19I")
CHANNELS = ("red", "green", "blue")


def words(data, kind="H"):
    result = array(kind)
    result.frombytes(data)
    if sys.byteorder != "little":
        result.byteswap()
    return result


def read_dump(path):
    with path.open("rb") as stream:
        if stream.read(4) != b"VHP1":
            raise ValueError("invalid Vita pixel dump magic")
        while header := stream.read(RECORD.size):
            if len(header) != RECORD.size:
                raise ValueError("truncated pixel dump header")
            draw, tick, after, *values = RECORD.unpack(header)
            if not 1 <= draw <= 1924 or after not in (0, 1):
                raise ValueError("invalid Vita pixel dump draw or phase")
            pages = [values[:8], values[8:]]
            for x, y, w, h, pitch, front, valid, dirty in pages:
                if (w, h) != (PAGE_WIDTH, PAGE_HEIGHT) or x + w > WIDTH or y + h > HEIGHT:
                    raise ValueError("draw page outside native VRAM")
                if front > 1 or valid > 1 or dirty > 1 or (valid and pitch < w):
                    raise ValueError("invalid draw-page ownership or pitch")
            payload = stream.read(2 * VRAM_BYTES + 2 * PAGE_BYTES)
            if len(payload) != 2 * VRAM_BYTES + 2 * PAGE_BYTES:
                raise ValueError(f"truncated pixel dump at draw {draw}")
            yield draw, tick, after, pages, payload[:VRAM_BYTES], payload[VRAM_BYTES:2 * VRAM_BYTES], (
                payload[2 * VRAM_BYTES:2 * VRAM_BYTES + PAGE_BYTES], payload[2 * VRAM_BYTES + PAGE_BYTES:])


def abgr_to_ps1(color):
    red = (color >> 3) & 31
    green = (color >> 11) & 31
    blue = (color >> 19) & 31
    return red | (green << 5) | (blue << 10) | (0x8000 if color >> 24 == 0 else 0)


def vram_hash(data):
    digest = 1469598103934665603
    for byte in data:
        digest = ((digest ^ byte) * 1099511628211) & 0xffffffffffffffff
    return f"{digest:016x}"


def expected_replay(executable, trace, output, draws):
    env = os.environ.copy()
    for key in list(env):
        if key.startswith(("VH_GPU_BENCH", "VH_GPU_RECORD")):
            del env[key]
    env.update(VH_GPU_REPLAY=str(trace.resolve()), VH_GPU_REPLAY_LAST=str(max(draws)),
               VH_GPU_REPLAY_SNAPSHOTS=",".join(map(str, sorted(draws))),
               VH_GPU_REPLAY_SNAPSHOT_DIR=str(output.resolve()), VH_GPU_REPLAY_DUMP_VRAM="1",
               VH_GPU_REPLAY_VERBOSE="1", VH_INTERNAL_SCALE="1", VH_RASTER_THREADS="1",
               VH_LANG="", VH_LANGPACK="", VH_HDPACK="0", SDL_VIDEODRIVER="dummy",
               ALSOFT_DRIVERS="null")
    run = subprocess.run([str(executable.resolve())], env=env, text=True, capture_output=True)
    (output / "software-replay.log").write_text(run.stdout + run.stderr)
    run.check_returncode()
    for draw in draws:
        if (output / f"draw-{draw:04d}.vram").stat().st_size != VRAM_BYTES:
            raise ValueError(f"invalid software VRAM size at draw {draw}")


def rgb555(color):
    components = [(color >> shift) & 31 for shift in (0, 5, 10)]
    return tuple((value << 3) | (value >> 2) for value in components)


def png(path, w, h, pixels):
    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data)))
    lines = b"".join(b"\0" + pixels[y * w * 3:(y + 1) * w * 3] for y in range(h))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" +
                     chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(lines)) + chunk(b"IEND", b""))


def image(path, data, region=(0, 0, WIDTH, HEIGHT)):
    x, y, w, h = region
    rgb = (rgb555(data[row * WIDTH + col])
           for row in range(y, y + h) for col in range(x, x + w))
    png(path, w, h, bytes(channel for pixel in rgb for channel in pixel))


def describe_difference(actual, expected, pages):
    counts = [0] * 3
    ranges = [[0, 0] for _ in range(3)]
    minimum = [[WIDTH, HEIGHT] for _ in range(3)]
    maximum = [[-1, -1] for _ in range(3)]
    totals = [0] * 3
    tiles = Counter()
    examples = []
    masks_added = masks_removed = mask_only = 0
    difference = bytearray(3 * WIDTH * HEIGHT)
    row_region = [[(x, x + w, n) for n, (x, y, w, h, *_) in enumerate(pages) if y <= row < y + h]
                  for row in range(HEIGHT)]
    for i, (got, want) in enumerate(zip(actual, expected)):
        if got == want:
            continue
        row, col = divmod(i, WIDTH)
        region = next((idx for left, right, idx in row_region[row] if left <= col < right), 2)
        totals[region] += 1
        minimum[region] = [min(minimum[region][0], col), min(minimum[region][1], row)]
        maximum[region] = [max(maximum[region][0], col), max(maximum[region][1], row)]
        tiles[(col // 32 * 32, row // 32 * 32)] += 1
        if len(examples) < 12:
            examples.append(f"({col},{row}) actual=0x{got:04x} expected=0x{want:04x}")
        delta = [((got >> shift) & 31) - ((want >> shift) & 31) for shift in (0, 5, 10)]
        mask_change = bool((got ^ want) & 0x8000)
        if mask_change:
            masks_added += bool(got & 0x8000)
            masks_removed += bool(want & 0x8000)
            mask_only += not any(delta)
        for ch, value in enumerate(delta):
            counts[ch] += bool(value)
            ranges[ch][0] = min(ranges[ch][0], value)
            ranges[ch][1] = max(ranges[ch][1], value)
        difference[i * 3:i * 3 + 3] = (bytes(min(255, 32 + abs(v)*7) if v else 0 for v in delta)
                                      if any(delta) else bytes((255, 0, 255)))
    total = sum(totals)
    lines = [f"Different VRAM words = {total}/{WIDTH*HEIGHT} ({100*total/(WIDTH*HEIGHT):.6f}%)."]
    for i, number in enumerate(totals):
        area = PAGE_WIDTH*PAGE_HEIGHT if i < 2 else WIDTH*HEIGHT-2*PAGE_WIDTH*PAGE_HEIGHT
        bounds = f" bbox={tuple(minimum[i])}..{tuple(maximum[i])}" if number else ""
        region = f"Draw page {i}" if i < 2 else "Outside the draw pages"
        lines.append(f"{region} = {number}/{area} ({100*number/area:.6f}%){bounds}.")
    lines += [f"{ch} changed in {counts[i]} pixels, signed 5-bit delta {ranges[i][0]}..{ranges[i][1]}, "
              f"max absolute error {max(map(abs, ranges[i]))}/31." for i, ch in enumerate(CHANNELS)]
    lines += [f"Mask changes = {masks_added} set, {masks_removed} cleared, {mask_only} mask-only.",
              f"Largest 32x32 blocks by differing pixels = {tiles.most_common(8)}.",
              *examples]
    return lines, difference


def analyze(records, output, software):
    report = []
    for draw, tick, after, pages, shadow, native, raw in records:
        label = f"draw-{draw:04d}-{'post' if after else 'pre'}"
        actual = words(native)
        expected_bytes = (software / f"draw-{draw:04d}.vram").read_bytes()
        expected = words(expected_bytes)
        cpu = words(shadow)
        independent = array("H", cpu)
        report.append(f"Draw {draw}, tick {tick}, {'after' if after else 'before'} presentation")
        report.append(f"Full native VRAM hash actual={vram_hash(native)} expected={vram_hash(expected_bytes)}.")
        for n, page in enumerate(pages):
            x, y, w, h, pitch, front, valid, dirty = page
            report.append(f"Page {n} x={x} y={y} size={w}x{h} pitch={pitch} front={front} "
                          f"valid={valid} dirty={dirty}.")
            if valid:
                abgr = words(raw[n], "I")
                alphas = Counter(color >> 24 for color in abgr)
                report.append(f"Page {n} alpha histogram (8 most frequent) = {alphas.most_common(8)}.")
                (output / f"{label}-page{n}.abgr").write_bytes(raw[n])
                shadow_diffs = expected_diffs = 0
                for row in range(h):
                    start = (y + row) * WIDTH + x
                    decoded = array("H", (abgr_to_ps1(c) for c in abgr[row*w:(row+1)*w]))
                    shadow_diffs += sum(a != b for a, b in zip(decoded, cpu[start:start+w]))
                    expected_diffs += sum(a != b for a, b in zip(decoded, expected[start:start+w]))
                    if dirty:
                        independent[start:start+w] = decoded
                report.append(f"Page {n} raw GPU decode differs from the CPU shadow at {shadow_diffs} words "
                              f"and from software at {expected_diffs} words.")
            image(output / f"{label}-page{n}-actual.png", actual, (x, y, w, h))
            image(output / f"{label}-page{n}-expected.png", expected, (x, y, w, h))
        readback_diffs = sum(a != b for a, b in zip(actual, independent))
        stale_diffs = sum(a != b for a, b in zip(actual, cpu))
        report.append(f"Normal SIMD/scalar decode vs independent ABGR composition = {readback_diffs} differing words.")
        report.append(f"CPU shadow vs authoritative snapshot = {stale_diffs} differing words.")
        lines, difference = describe_difference(actual, expected, pages)
        report.extend(lines)
        report.append("")
        (output / f"{label}-actual.vram").write_bytes(native)
        (output / f"{label}-shadow.vram").write_bytes(shadow)
        image(output / f"{label}-actual.png", actual)
        image(output / f"{label}-expected.png", expected)
        png(output / f"{label}-diff.png", WIDTH, HEIGHT, difference)
    (output / "report.txt").write_text("\n".join(report), encoding="utf-8")
    print("\n".join(report))


def compare_baseline(records, baseline, output, software):
    by_draw = {(draw, tick, after): native for draw, tick, after, _, _, native, _ in baseline}
    report = []
    for draw, tick, after, _, _, native, _ in records:
        previous = by_draw.get((draw, tick, after))
        if previous is None:
            continue
        expected = words((software / f"draw-{draw:04d}.vram").read_bytes())
        before, now = words(previous), words(native)
        totals = [0, 0]
        masks = [0, 0]
        rgb_total = [0, 0]
        rgb_peak = [0, 0]
        repaired = introduced = 0
        for old, new, ref in zip(before, now, expected):
            repaired += old != ref and new == ref
            introduced += old == ref and new != ref
            for index, value in enumerate((old, new)):
                if value == ref:
                    continue
                totals[index] += 1
                masks[index] += bool((value ^ ref) & 0x8000)
                delta = [abs(((value >> shift) & 31) - ((ref >> shift) & 31))
                         for shift in (0, 5, 10)]
                rgb_total[index] += sum(delta)
                rgb_peak[index] = max(rgb_peak[index], *delta)
        report.extend((
            f"Draw {draw}, tick {tick}, {'after' if after else 'before'} presentation",
            f"Different words {totals[0]} -> {totals[1]} "
            f"({100*totals[0]/len(expected):.6f}% -> {100*totals[1]/len(expected):.6f}%).",
            f"Repaired {repaired}, introduced {introduced}.",
            f"Total absolute RGB component error {rgb_total[0]} -> {rgb_total[1]} five-bit levels.",
            f"Peak RGB component error {rgb_peak[0]}/31 -> {rgb_peak[1]}/31.",
            f"Mask mismatch words {masks[0]} -> {masks[1]}.",
            "",
        ))
    if not report:
        raise ValueError("capture and baseline contain no matching draw, tick and presentation phase")
    (output / "comparison.txt").write_text("\n".join(report), encoding="utf-8")
    print("\n".join(report))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dump", type=Path, help="benchmark-pixels.vhp copied from the Vita")
    parser.add_argument("--baseline", type=Path, help="earlier VHP capture for an error-count comparison")
    parser.add_argument("--exe", type=Path, required=True, help="desktop replay executable")
    parser.add_argument("--trace", type=Path, required=True, help="original local recovered VHT")
    parser.add_argument("--out", type=Path, required=True, help="private output directory")
    args = parser.parse_args()
    try:
        records = list(read_dump(args.dump))
        if not records:
            raise ValueError("Vita pixel dump has no snapshots")
        args.out.mkdir(parents=True, exist_ok=True)
        software = args.out / "software"
        software.mkdir(exist_ok=True)
        expected_replay(args.exe, args.trace, software, {record[0] for record in records})
        analyze(records, args.out, software)
        if args.baseline:
            compare_baseline(records, read_dump(args.baseline), args.out, software)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(2, f"pixel diff: {error}\n")


if __name__ == "__main__":
    main()
