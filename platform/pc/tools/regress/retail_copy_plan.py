#!/usr/bin/env python3
"""Verify each original ARM object's runtime copy record and native destination."""
import argparse
import csv
from pathlib import Path
import struct
import sys

from retail_elf_audit import Elf


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("baseline", "candidate", "original", "inventory"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    baseline, candidate = Elf(args.baseline), Elf(args.candidate)
    original = args.original.read_bytes()
    with args.inventory.open(newline="") as source:
        rows = list(csv.DictReader(source))
    old = {(obj[4], *obj[:3]): obj for obj in baseline.objects if obj[3] is not None}
    new = {(obj[4], obj[0].split(".")[0]): obj for obj in candidate.objects if obj[2] == ".bss"}
    records = {}
    section_offsets = []
    for name, size, section, data, _, _, section_offset in candidate.objects:
        if section != "vh_retail_tables":
            continue
        assert name.startswith("pc_retail_copy_") and size == 12
        native, psx, width = struct.unpack("<3I", data)
        section_offsets.append(section_offset)
        records.setdefault((psx, width), []).append((name, native, section_offset))
    assert sorted(section_offsets) == list(range(0, 12 * len(section_offsets), 12))
    remaining = []
    for row in rows:
        count = int(row["matching_bytes"])
        psx = int(row["original_address"], 16)
        file_offset = int(row["original_file_offset"], 16)
        prior = old[(int(row["elf_vma"], 16), row["symbol"], count, row["elf_section"])]
        assert prior[3] == original[file_offset:file_offset + count]
        if row["classification"] == "retail":
            entries = records[(psx, count)]
            base = row["symbol"].split(".")[0]
            match = next(i for i, record in enumerate(entries)
                         if record[0].split(".")[0] == f"pc_retail_copy_{base}")
            _, address, section_offset = entries.pop(match)
            after = new[(address, base)]
            assert after[1] == count and after[3] is None
            row.update(action="runtime copy", candidate_symbol=after[0], candidate_section=".bss",
                       candidate_section_offset=hex(after[6]), candidate_elf_file_offset="",
                       descriptor_section_offset=hex(section_offset))
        else:
            after = next(item for item in candidate.objects
                         if item[0] == row["symbol"] and item[3] == prior[3])
            row.update(action="retained", candidate_symbol=after[0], candidate_section=after[2],
                       candidate_section_offset=hex(after[6]), candidate_elf_file_offset=hex(after[5]),
                       descriptor_section_offset="")
            remaining.append(row)
    assert all(not entries for entries in records.values())
    writer = csv.DictWriter(sys.stdout, fieldnames=rows[0])
    writer.writeheader()
    writer.writerows(rows)
    print(f"Verified {len(rows) - len(remaining)} copy records from the baseline ARM ELF.",
          file=sys.stderr)


if __name__ == "__main__":
    main()
