#!/usr/bin/env python3
"""Map exact Vita ELF retail matches to source, ELF offsets, and original executable offsets."""
import argparse
import csv
from functools import lru_cache
from pathlib import Path
import re
import subprocess
import sys

from retail_elf_audit import Elf, find_retail_match


DIE = re.compile(r'^\s*<\d+><([\da-f]+)>:.*?\(DW_TAG_(\w+)\)')
ATTR = re.compile(r'^\s*<[\da-f]+>\s+DW_AT_(\w+)\s+:\s+(.*)')
ADDR = re.compile(r'DW_OP_addr: (?:0x)?([\da-f]+)')
REF = re.compile(r'<0x([\da-f]+)>')


def dwarf_locations(lines, wanted):
    unit, mode, record = None, None, None
    declarations, locations = {}, {}

    def finish():
        if not record:
            return
        declarations[record["offset"]] = record
        address = record.get("address")
        if address in wanted:
            locations.setdefault(address, []).append(record)

    for line in lines:
        if match := DIE.match(line):
            finish()
            tag = match[2]
            mode = tag if tag in ("compile_unit", "variable") else None
            record = {"offset": match[1], "unit": unit} if tag == "variable" else None
            continue
        if not mode or not (match := ATTR.match(line)):
            continue
        key, value = match.groups()
        if key == "name":
            name = value.rsplit("): ", 1)[-1]
            if name.startswith("("):
                name = name.split(") ", 1)[-1]
            if mode == "compile_unit":
                unit = name
            else:
                record["name"] = name
        elif record:
            if key == "decl_line":
                record["line"] = int(value.split()[-1])
            elif key in ("specification", "abstract_origin") and (ref := REF.search(value)):
                record["reference"] = ref[1]
            elif key == "location" and (address := ADDR.search(value)):
                record["address"] = int(address[1], 16)
    finish()
    for address, matches in locations.items():
        for item in matches:
            parent = declarations.get(item.get("reference"), {})
            for key in ("name", "line", "unit"):
                if key not in item and key in parent:
                    item[key] = parent[key]
    return locations


@lru_cache
def game_sources(root):
    return {source.relative_to(root).as_posix(): source.read_text(errors="replace")
            for folder in ("src", "platform/pc/src") for source in (root / folder).rglob("*.c")}


def source_location(root, locations, address, name):
    name = name.split(".")[0]
    for item in locations.get(address, []):
        if item.get("name", "").lower() != name.lower():
            continue
        if not (unit := item.get("unit")):
            continue
        try:
            file = Path(unit).resolve().relative_to(root)
        except ValueError:
            continue
        text = game_sources(root).get(file.as_posix())
        if text is None:
            continue
        lines = text.splitlines()
        reported = item.get("line", 0)
        # An extern declaration DIE may supply a header line. Find the sole
        # definition in that case, while keeping exact lines for repeated locals.
        definition = re.compile(r'\b' + re.escape(name) + r'\s*(?:\[[^\]]*\]\s*)*=')
        candidates = [i for i, line in enumerate(lines, 1) if definition.search(line)]
        if candidates:
            nearest = min(candidates, key=lambda n: abs(n - reported))
            return file.as_posix(), nearest
        return file.as_posix(), reported
    # GCC emits address-less specification DIEs for some exported objects.
    # A uniquely initialized definition still identifies the translation unit.
    definition = re.compile(r'^[ \t]*(?:[A-Za-z_]\w*[ \t]+)+\**' + re.escape(name) +
                            r'\s*(?:\[[^\]]*\]\s*)*=', re.M)
    candidates = []
    for source, text in game_sources(root).items():
        for match in definition.finditer(text):
            candidates.append((source, 1 + text.count("\n", 0, match.start())))
    if len(candidates) == 1:
        return candidates[0]
    return "", 0


def provenance(source, name):
    if name == "s_revStudioC":
        return ("platform preset", "Standard PS1 SDK Studio Large reverb register preset, independently used by the PC SPU backend.")
    if not source.startswith("src/"):
        return ("review", "Source provenance requires review.")
    if name.startswith("gGlyphStrip") or name.startswith("gClassIcon") or name.startswith("mappings"):
        return ("retail", "Game UI glyph-index templates, layout, or character mapping.")
    if "AnimData" in name or name.startswith(("animData", "D_801020")):
        return ("retail", "Game sprite or effect animation commands.")
    if "TileModel" in name or name.startswith(("sSlidingFaces", "sGfxSets")):
        return ("retail", "Game map geometry or map-specific graphic parameters.")
    if "MapObjects" in name or "mimicData" in name:
        return ("retail", "Game-specific map entities or mimic configurations.")
    if name == "movies.0":
        return ("retail", "Game disc movie locations, lengths, skip rules, and volume metadata.")
    if source == "src/core/audio.c":
        return ("retail", "Game sequence metadata or sound-bank memory assignments.")
    if source == "src/battle/math.c":
        return ("retail", "Game combat coefficients. These are balancing parameters, not a standard math table.")
    if name.startswith("sView") or name.startswith("overheadMapZoom"):
        return ("retail", "Game camera and visibility layout parameters.")
    if name.startswith("gCard"):
        return ("retail", "Game memory-card pathname and save identity.")
    if name.startswith(("sCluts", "sFlashingPatternsGfx", "sItemIconStrip")):
        return ("retail", "Game graphics, palette, or item-icon layout descriptors.")
    if "Text" in name or "Name" in name:
        return ("retail", "Game UI text or name encodings.")
    return ("retail", "Game-specific table or parameters in the matching game implementation.")


def rows(elf, image, symbols, root, debug_lines):
    known = dict(re.findall(r'^(\w+)\s*=\s*(0x[\da-fA-F]+);', symbols, re.M))
    candidates = []
    for item in elf.objects:
        name, count, section, data, vma, file_offset, offset = item
        if data is not None and count >= 4 and any(data):
            if match := find_retail_match(name, data, image, known):
                candidates.append((item, match))
    locations = dwarf_locations(debug_lines, {item[4] for item, _ in candidates})
    for item, (psx, evidence) in sorted(candidates, key=lambda row: (-row[0][1], row[0][0], row[0][4])):
        name, count, section, data, vma, file_offset, offset = item
        source, line = source_location(root, locations, vma, name)
        label, nature = provenance(source, name)
        yield dict(source=source, line=line, symbol=name, elf_section=section, elf_section_offset=hex(offset),
                   elf_file_offset=hex(file_offset), elf_vma=hex(vma), matching_bytes=count,
                   original_address=hex(psx), original_file_offset=hex(psx - 0x80010000 + 0x800),
                   trailing_zero_bytes=count - len(data.rstrip(b'\0')), evidence=evidence,
                   classification=label, nature=nature)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("exe", type=Path)
    parser.add_argument("symbols", type=Path)
    debug = parser.add_mutually_exclusive_group(required=True)
    debug.add_argument("--dwarf", type=Path)
    debug.add_argument("--readelf", type=Path)
    args = parser.parse_args()
    root = args.symbols.resolve().parent
    elf, image = Elf(args.elf), args.exe.read_bytes()
    symbols = args.symbols.read_text()
    if args.dwarf:
        with args.dwarf.open(errors="replace") as f:
            result = list(rows(elf, image, symbols, root, f))
    else:
        with subprocess.Popen([args.readelf, "--debug-dump=info", "--wide", args.elf],
                              stdout=subprocess.PIPE, text=True, errors="replace") as p:
            result = list(rows(elf, image, symbols, root, p.stdout))
            if p.wait():
                raise SystemExit("readelf failed")
    if result:
        writer = csv.DictWriter(sys.stdout, fieldnames=result[0])
        writer.writeheader()
        writer.writerows(result)


if __name__ == "__main__":
    main()
