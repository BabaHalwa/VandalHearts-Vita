#!/usr/bin/env python3
"""Report named retail data still present in the private Vita ELF, without writing retail bytes."""
import argparse
from pathlib import Path
import re
import struct


def string(data, offset):
    return data[offset:data.index(b'\0', offset)].decode("ascii", "replace")


class Elf:
    def __init__(self, path):
        data = path.read_bytes()
        assert data[:6] == b'\x7fELF\x01\x01', "expected a 32-bit little-endian Vita ELF"
        table, = struct.unpack_from("<I", data, 32)
        stride, count, string_index = struct.unpack_from("<3H", data, 46)
        sections = [struct.unpack_from("<10I", data, table + i * stride) for i in range(count)]
        str_offset, str_size = sections[string_index][4:6]
        section_names = data[str_offset:str_offset + str_size]
        self.symbols = {}
        self.objects = []
        self.allocated = []
        for section in sections:
            _, kind, flags, _, offset, size, link, _, _, entry = section
            if flags & 2 and kind not in (0, 8):
                self.allocated.append(data[offset:offset + size])
            if kind != 2:
                continue
            sym_str_offset, sym_str_size = sections[link][4:6]
            sym_strings = data[sym_str_offset:sym_str_offset + sym_str_size]
            for i in range(0, size, entry):
                name_offset, value, width, info, _, index = struct.unpack_from("<3IBBH", data, offset + i)
                if (info & 15) != 1 or width == 0 or index == 0 or index >= count:
                    continue
                name = string(sym_strings, name_offset)
                dest = sections[index]
                start = dest[4] + value - dest[3]
                section_name = string(section_names, dest[0])
                payload = data[start:start + width] if dest[1] != 8 and dest[2] & 2 else None
                self.symbols[name] = (width, section_name, payload)
                self.objects.append((name, width, section_name, payload, value, start, value - dest[3]))


def hits(data, needle):
    return any(needle in section for section in data)


def check_replacements(baseline, candidate, image, old_source, new_source, named_source):
    old_arrays = dict(re.findall(r'_init_bytes_(\w+)\[\d+\] = \{([0-9,]+)\}', old_source))
    new_copies = re.findall(r'PC_RetailCopy\(\(void \*\)&(\w+), sizeof\(\w+\) < (\d+) \? '
                            r'sizeof\(\w+\) : \d+, (0x[\da-f]+)\)', new_source)
    assert set(old_arrays) == {name for name, _, _ in new_copies}
    checked_bytes = 0
    for name, size, address in new_copies:
        offset = int(address, 16) - 0x80010000 + 0x800
        old_bytes = bytes(map(int, old_arrays[name].split(",")))
        assert len(old_bytes) == int(size) and old_bytes == image[offset:offset + int(size)], name
        checked_bytes += int(size)
    print(f"ARM copy plan matches {len(new_copies)} beta initializers ({checked_bytes:,} source bytes).")
    old = {name: entry for name, entry in baseline.symbols.items() if name.startswith("_init_bytes_")}
    assert old and not any(name.startswith("_init_bytes_") for name in candidate.symbols)
    print(f"Generated initialization constants: {len(old)} objects, {sum(row[0] for row in old.values()):,} "
          "bytes before, zero after.")
    named = re.findall(r'X\(\w+, (\w+), \[[^,]+, (0x[\da-f]+), (\d+)\)', named_source)
    assert named
    for name, address, size in named:
        offset, size = int(address, 16) - 0x80010000 + 0x800, int(size)
        assert baseline.symbols[name][2] == image[offset:offset + size], name
        assert candidate.symbols[name][0] == size and candidate.symbols[name][2] is None, name
    print(f"{len(named)} additional source-defined tables moved to uninitialized storage "
          f"({sum(int(size) for _, _, size in named):,} bytes).")
    for name in ("sUnitAnimDataBlob", "sBattleEnemyInitBlob", "sBattlePartyInitBlob", "sEventAnimBlob",
                 "sEvtAltBlob", "sSpriteBoxQuadBlob", "sMapTileModels_801009bc", "sMapTileModel_80100e9c",
                 "sFontGlyphBitmaps", "pc_kanji_charset2"):
        size, _, payload = baseline.symbols[name]
        after = candidate.symbols.get(name)
        assert after is None or after[2] is None, name
        probe = payload[:128] if name != "pc_kanji_charset2" else payload[147 * 30:151 * 30]
        # Models, font and other complete buffers are compared. A short sequence may be
        # duplicated elsewhere in the decompiled source, so report probe hits separately.
        assert not hits(candidate.allocated, payload), name
        print(f"{name}: {size:,} initialized bytes -> "
              f"{'absent' if after is None else after[1] + ' (' + str(after[0]) + ' bytes)'}; "
              f"short probe {'still found elsewhere' if hits(candidate.allocated, probe) else 'absent'}.")
    for address, label in [(0x800ee9f8, "spell labels"), (0x800ef3d8, "item descriptions"),
                           (0x800ef56c, "second item table"), (0x8010102c, "string table")]:
        start = address - 0x80010000 + 0x800
        value, = struct.unpack_from("<I", image, start + 4)
        p = value - 0x80010000 + 0x800
        raw = image[p:image.index(b'\0', p) + 1]
        print(f"{label} entry 1 ({len(raw)} bytes): "
              f"{'present' if hits(baseline.allocated, raw) else 'absent'} -> "
              f"{'present' if hits(candidate.allocated, raw) else 'absent'}.")


def find_retail_match(name, data, image, known):
    clean = name.split(".")[0]
    symbolic = known.get(clean)
    if symbolic is None:
        match = re.search(r'_([89][0-9a-fA-F]{7})$', clean)
        symbolic = '0x' + match[1] if match else None
    if symbolic:
        address = int(symbolic, 16)
        offset = address - 0x80010000 + 0x800
        if offset >= 0x800 and image[offset:offset + len(data)] == data:
            return address, "mapped exact"
    if len(data) >= 32 and len(set(data)) >= 8:
        offset = image.find(data, 0x800)
        if offset >= 0 and image.find(data, offset + 1) < 0:
            return 0x80010000 + offset - 0x800, "unique byte match"
    return None


def report_residual(elf, image, symbols):
    known = dict(re.findall(r'^(\w+)\s*=\s*(0x[\da-fA-F]+);', symbols, re.M))
    rows = []
    for name, (size, section, data) in elf.symbols.items():
        if data is None or size < 4 or not any(data):
            continue
        match = find_retail_match(name, data, image, known)
        if match:
            rows.append((name, size, section, *match))
    print(f"Residual exact named-object matches: {len(rows)} objects, "
          f"{sum(row[1] for row in rows):,} bytes (lower bound, excludes many inline constants).")
    for name, size, section, address, confidence in sorted(rows, key=lambda row: (-row[1], row[0])):
        print(f"{address:#010x} {size:6d} {section:10s} {name} ({confidence})")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("psx_exe", type=Path)
    parser.add_argument("symbols", type=Path)
    parser.add_argument("--baseline-data", type=Path, required=True)
    parser.add_argument("--candidate-data", type=Path, required=True)
    args = parser.parse_args()
    image = args.psx_exe.read_bytes()
    baseline, candidate = Elf(args.baseline), Elf(args.candidate)
    named = Path(__file__).resolve().parents[2] / "src/pc_retail_source_tables.h"
    check_replacements(baseline, candidate, image, args.baseline_data.read_text(),
                       args.candidate_data.read_text(), named.read_text())
    report_residual(candidate, image, args.symbols.read_text())


if __name__ == "__main__":
    main()
