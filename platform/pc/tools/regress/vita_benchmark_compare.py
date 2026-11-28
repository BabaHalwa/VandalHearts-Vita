#!/usr/bin/env python3
"""Compare full-VRAM fingerprints from Vita rendering correctness runs."""

import argparse
import csv
from pathlib import Path


def load(path):
    frames = {}
    with path.open(newline="") as source:
        for row in csv.DictReader(source):
            draw = int(row["draw"])
            if draw in frames:
                raise ValueError(f"{path} has duplicate draw {draw}")
            frames[draw] = (int(row["tick"]), int(row["vram"], 16))
    if not frames:
        raise ValueError(f"{path} has no draws")
    return frames


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidates", type=Path, nargs="+")
    args = parser.parse_args()
    reference = load(args.reference)
    result = 0
    for path in args.candidates:
        candidate = load(path)
        missing = candidate.keys() - reference.keys()
        if missing:
            raise ValueError(f"{path} starts using a draw outside the reference at {min(missing)}")
        draws = sorted(candidate)
        if draws != list(range(draws[0], draws[-1] + 1)):
            raise ValueError(f"{path} has a gap in its draw range")
        if any(reference[d][0] != candidate[d][0] for d in draws):
            raise ValueError(f"{path} has different tick markers")
        differences = [d for d in draws if reference[d][1] != candidate[d][1]]
        if differences:
            first = differences[0]
            print(f"{path.name}: {len(differences)}/{len(draws)} differ, first draw {first} "
                  f"tick {candidate[first][0]} expected {reference[first][1]:016x} "
                  f"got {candidate[first][1]:016x}")
            result = 1
        else:
            print(f"{path.name}: all {len(draws)} draw fingerprints match")
    return result


if __name__ == "__main__":
    raise SystemExit(main())
