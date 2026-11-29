#!/usr/bin/env python3
"""Compare runtime USA data and relocations to a locally generated embedded beta."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile


def options():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path, help="embedded beta datagen directory")
    parser.add_argument("runtime", type=Path, help="runtime host datagen directory")
    parser.add_argument("exe", type=Path, help="local reference SLUS_004.47")
    parser.add_argument("disc", type=Path)
    parser.add_argument("data_dir", type=Path, help="directory with the local BIOS or KROM")
    parser.add_argument("--static-baseline", type=Path, help="same-ABI generated_data.c if different")
    return parser.parse_args()


def initializer(source, name):
    return re.search(r'\b' + re.escape(name) + r'\[\d+\]\s*=\s*\{([^}]+)\}', source)[1]


def blob(source, name):
    return bytes(int(v.strip(), 0) for v in initializer(source, name).split(",") if v.strip())


def source_address(image, contents):
    offset = image.index(contents)
    assert offset >= 0x800 and image.find(contents, offset + 1) == -1
    return 0x80010000 + offset - 0x800


def static_comparison(args, working):
    old = (args.static_baseline or args.baseline / "generated_data.c").read_text()
    new = (args.runtime / "generated_data.c").read_text()
    old_bytes = dict(re.findall(r'_init_bytes_(\w+)\[\d+\] = \{([0-9,]+)\}', old))
    copies = re.findall(r'PC_RetailCopy\(\(void \*\)&(\w+), sizeof\(\w+\) < (\d+) \? '
                        r'sizeof\(\w+\) : \d+, (0x[\da-f]+)\)', new)
    assert old_bytes and set(old_bytes) == {name for name, _, _ in copies}
    checks, total = [], 0
    for name, size, _ in copies:
        values = bytes(map(int, old_bytes[name].split(",")))
        assert len(values) == int(size), name
        total += len(values)
        literal = "".join(f"\\x{b:02x}" for b in values)
        chunks = [literal[i:i+192] for i in range(0, len(literal), 192)]
        string = '\n'.join(f'"{chunk}"' for chunk in chunks)
        checks.append(f'    assert(!memcmp((const void *)&{name},\n{string}, '
                      f'sizeof({name}) < {size} ? sizeof({name}) : {size}));')
    path = working / "static.c"
    path.write_text(new + '\n#include <assert.h>\nvoid CheckStatic(void) {\n' +
                    '\n'.join(checks) + '\n}\n')
    return len(copies), total


def tables_comparison(args, working):
    image = args.exe.read_bytes()
    src = args.baseline / "generated_sources"
    names = ("battle_data", "unit_anim_data", "sprite_box_quads", "event_anim_data", "evt_entities",
             "item_descriptions", "spell_descriptions", "string_table", "kanji_font")
    sources = {name: (src / f"pc_{name}.c").read_text() for name in names}
    # The retail name/source maps are derived solely from the old generated C and the local image.
    arrays = ("gBattleEnemyUnitInitialStates gBattlePartyUnitInitialStates gSpriteBoxQuads "
              "gUnitAnimSets gEvtEntities gSpellDescriptions gItemDescriptions gItemDescriptions2 "
              "gStringTable pc_kanji_charset2").split()
    anims = re.findall(r'^u8 \*(gAnimSet_\w+)\[(\d+)\]', sources["event_anim_data"], re.M)
    arrays += [name for name, _ in anims] + ["gAnimSet_80101fc0"]
    preamble = ['#include <assert.h>', '#include <stdio.h>', '#include "pc_retail_tables.c"',
                '#include "pc_retail_declared.h"',
                'static u8 testGlobal[32];',
                'PC_RETAIL_COPY_ON_SETUP(testGlobal, 0x800fe53c, 32);',
                'static u8 *TestLocal(void) {',
                '    static u8 testLocal[32];',
                '    PC_RETAIL_COPY_ON_SETUP(testLocal, 0x800fe55c, 32);',
                '    return testLocal;',
                '}',
                '#define DEFINE_SOURCE(type, name, dims, address, size) type name dims;',
                'PC_RETAIL_SOURCE_TABLES(DEFINE_SOURCE)',
                '#undef DEFINE_SOURCE',
                'MapTileModel sMapTileModels_801009bc[4], sMapTileModel_80100e9c;',
                'u8 sFontGlyphBitmaps[156][9], *gStringTable[101];',
                'extern unsigned char pc_kanji_charset2[];', 'void CheckStatic(void);',
                'static u8 *ref_gStringTable[101];',
                '#define EvtEntityProperties RefEvtEntityProperties']
    preamble += [f'#define {name} ref_{name}' for name in arrays]
    preamble.append('extern u8 *gAnimSet_80101fc0[56];')
    for name, source in sources.items():
        if name == "evt_entities":
            source = re.sub(r'^extern u8 \*\w+\[\];\s*$', '', source, flags=re.M)
        source = source.replace('extern unsigned char *gStringTable[101];', '')
        preamble.append(source)
    unpack = subprocess.check_output(
        ["git", "-c", f"safe.directory={Path.cwd().as_posix()}", "show", "c849a35:src/maps/unpack.c"],
        text=True)
    start = unpack.index("u8 D_80101DB4[]")
    end = unpack.index("u8 D_801020A0[]", start)
    preamble.append(unpack[start:end])
    preamble += [f'#undef {name}' for name in arrays] + ['#undef EvtEntityProperties']

    def include_text(name):
        return (args.baseline / "generated_assets/assets" / (name + ".inc")).read_text()

    preamble += ['static MapTileModel ref_map32[4] = {', include_text("801009bc"), '};',
                 'static MapTileModel ref_map35 = {', include_text("80100e9c"), '};',
                 'static u8 ref_glyphs[128][9] = {', include_text("801012e4"), '};']
    checks = ['static void CheckTables(void) {']
    checks += ['assert(!memcmp(testGlobal, PC_RetailAt(0x800fe53c, 32), 32));',
               'assert(!memcmp(TestLocal(), PC_RetailAt(0x800fe55c, 32), 32));']
    checks += ['#define CHECK_SOURCE(type, name, dims, address, size) '
               'assert(!memcmp(name, PC_RetailAt(address, size), size));',
               'PC_RETAIL_SOURCE_TABLES(CHECK_SOURCE)',
               '#undef CHECK_SOURCE']
    for name, ref in [('sMapTileModels_801009bc', 'ref_map32'), ('sMapTileModel_80100e9c', 'ref_map35'),
                      ('sFontGlyphBitmaps', 'ref_glyphs'), ('pc_kanji_charset2', 'ref_pc_kanji_charset2')]:
        checks.append(f'assert(!memcmp(&{name}, &{ref}, sizeof({ref})));')
    for unit, length in re.findall(r'static const u8 \*sUnitAnimSet_(\d+)\[(\d+)\]', sources["unit_anim_data"]):
        match = re.search(r'\(u8 \*\*\)sUnitAnimSet_' + unit + r', /\* unit (\d+)', sources["unit_anim_data"])
        checks.append(f'CheckStrips(gUnitAnimSets[{match[1]}], (u8 **)sUnitAnimSet_{unit}, {length}, unitBase, sUnitAnimDataBlob);')
    checks += ['for (unsigned i = 0; i < 489; ++i) for (unsigned j = i; j < 489; ++j)',
               '    assert((gUnitAnimSets[i] == gUnitAnimSets[j]) == (ref_gUnitAnimSets[i] == ref_gUnitAnimSets[j]));']
    for name, count in anims:
        checks.append(f'CheckStrips({name}, ref_{name}, {count}, sceneBase, sEventAnimBlob);')
    special = re.search(r'u8 \*gAnimSet_80101fc0\[\]\s*=\s*\{([^}]+)\}', unpack)[1]
    for i, addr in enumerate(re.findall(r'D_([0-9A-Fa-f]+)', special)):
        checks.append(f'assert(gAnimSet_80101fc0[{i}] == PC_RetailAt(0x{addr}, 1));')

    for name, reference, count in [
        ("gBattleEnemyUnitInitialStates", "sBattleEnemyInitBlob", 74),
        ("gBattlePartyUnitInitialStates", "sBattlePartyInitBlob", 50),
    ]:
        addr = source_address(image, blob(sources["battle_data"], reference))
        checks.append(f'for (unsigned i=0; i<{count}; i++) {{')
        checks.append(f'    if (ref_{name}[i]) assert((u8 *){name}[i] == PC_RetailAt(0x{addr:x} + '
                      f'((u8 *)ref_{name}[i] - {reference}), 1));')
        checks.append(f'    else assert(!{name}[i]);')
        checks.append('}')
    checks += ['for (unsigned i=0; i<19; i++) {',
               '    assert(!memcmp(gSpriteBoxQuads[i], ref_gSpriteBoxQuads[i], sizeof(Quad)));',
               '    for (unsigned j=i; j<19; j++)',
               '        assert((gSpriteBoxQuads[i] == gSpriteBoxQuads[j]) == (ref_gSpriteBoxQuads[i] == ref_gSpriteBoxQuads[j]));',
               '}']
    for name, count in [("gStringTable", 101), ("gSpellDescriptions", 72),
                        ("gItemDescriptions", 101), ("gItemDescriptions2", 101)]:
        checks += [f'for (unsigned i=0; i<{count}; i++) {{',
                   f'    if (ref_{name}[i]) assert({name}[i] && !strcmp((char *){name}[i], (char *)ref_{name}[i]));',
                   f'    else assert(!{name}[i]);', '}']

    named = anims + [("gAnimSet_80101fc0", 56), ("gUnitAnimSets", 144)]
    slots = ['static void CheckSet(u8 **actual, u8 **reference) {',
             'if (!reference) { assert(!actual); return; }']
    for name, count in named:
        slots.append(f'for (unsigned i=0; i<{count}; i++) if (reference == (u8 **)(ref_{name}+i))'
                     f' {{ assert(actual == (u8 **)({name}+i)); return; }}')
    slots += ['for (unsigned i=0; i<144; i++) if (reference == ref_gUnitAnimSets[i])'
              ' { assert(actual == gUnitAnimSets[i]); return; }']
    anonymous = re.findall(r'static u8 \*(sArr_([0-9a-f]{8}))\[\]', sources["evt_entities"])
    for name, addr in anonymous:
        slots += [f'if (reference == {name}) {{ u8 **resolved;',
                  f'    assert(ResolveSet(0x{addr}, &resolved) && actual == resolved);',
                  f'    CheckStrips(actual, {name}, sizeof({name})/sizeof(*{name}), unnamedBase, sEvtAltBlob);',
                  '    return;', '}']
    slots += ['assert(0 && "missing reference animation alias");', '}']
    events = set(map(int, re.findall(r'static EvtEntityProperties sEvt_(\d+)\[\]', sources["evt_entities"])))
    for i in range(95):
        if i not in events:
            checks.append(f'assert(!gEvtEntities[{i}]);')
            continue
        checks += [f'for (unsigned j=0; j<sizeof(sEvt_{i})/sizeof(*sEvt_{i}); j++) {{',
                   f'    const EvtEntityProperties *actual = &gEvtEntities[{i}][j];',
                   f'    const RefEvtEntityProperties *reference = &sEvt_{i}[j];',
                   '    assert(actual->stripIdxA == reference->stripIdxA && actual->stripIdxB == reference->stripIdxB);',
                   '    CheckSet(actual->baseAnims, reference->baseAnims);',
                   '    CheckSet(actual->altAnims, reference->altAnims);', '}']
    checks.append('}')
    bases = [
        ("unitBase", source_address(image, blob(sources["unit_anim_data"], "sUnitAnimDataBlob"))),
        ("sceneBase", source_address(image, blob(sources["event_anim_data"], "sEventAnimBlob"))),
        ("unnamedBase", source_address(image, blob(sources["evt_entities"], "sEvtAltBlob"))),
    ]
    preamble += [f'static const uint32_t {name} = 0x{addr:x};' for name, addr in bases]
    preamble += [
        'static void CheckStrips(u8 **actual, u8 **reference, unsigned count, '
        'uint32_t address, const u8 *expected) {',
        '    for (unsigned i=0; i<count; ++i)',
        '        if (reference[i]) assert(actual[i] == PC_RetailAt(address + (reference[i]-expected), 1));',
        '        else assert(!actual[i]);',
        '}',
    ]
    preamble += slots + checks + [
        'static void InterruptSetup(const char *stage, unsigned percent) {',
        '    (void)stage;',
        '    if (percent >= 40) _Exit(42);',
        '}',
        'int main(int argc, char **argv) {',
        '    assert(argc == 3 || argc == 4);',
        '    const char *error = PC_RetailLoad(argv[1], argv[2], argc == 4 ? InterruptSetup : NULL);',
        '    if (error) { fprintf(stderr, "%s\\n", error); return 1; }',
        '    CheckStatic(); CheckTables();',
        '    return 0;',
        '}',
    ]
    (working / "tables.c").write_text('\n'.join(preamble) + '\n')


def main():
    args = options()
    pc = Path(__file__).resolve().parents[2]
    with tempfile.TemporaryDirectory(prefix="vh-retail-verify-") as temp:
        work = Path(temp)
        count, size = static_comparison(args, work)
        tables_comparison(args, work)
        subprocess.run([os.environ.get("CC", "cc"), "-O1", "-g", "-std=gnu99", "-DPERMUTER",
                        "-DPC_PORT", "-DVH_RUNTIME_FINAL_DATA", "-fno-builtin-csqrt", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-no-pie", f"-I{pc / 'src'}", f"-I{pc / 'include'}",
                        f"-I{args.runtime / 'include_stage'}", str(work / "tables.c"),
                        str(work / "static.c"), str(pc / "src/pc_retail.c"), "-o", str(work / "verify")],
                       check=True)
        run = [work / "verify", args.disc, args.data_dir]
        assert subprocess.run(run + ["interrupt"]).returncode == 42
        subprocess.run(run, check=True)
    print(f"Runtime match: {count} static copy records ({size} source bytes), battle/animation/event "
          "relocations, sprite quads, retail glyphs/models, BIOS glyphs and text.")
    print("Interrupted setup at 40% or later and restarted successfully without a cache.")


if __name__ == "__main__":
    main()
