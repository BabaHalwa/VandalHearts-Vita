#include "pc_retail.h"
#include "pc_retail_source_tables.h"
#include "graphics.h"
#include <stdlib.h>
#include <string.h>

/* The disc layout is byte-exact little endian. Host pointers are built separately. */
#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error The runtime tables require a little-endian host.
#endif
_Static_assert(sizeof(MapTileModel) == 304 && sizeof(Quad) == 32, "PS1 geometry layout");
_Static_assert(sizeof(BattleEnemyUnitInitialState) == 8 &&
               sizeof(BattlePartyUnitInitialState) == 4, "PS1 battle layout");

BattleEnemyUnitInitialState *gBattleEnemyUnitInitialStates[74];
BattlePartyUnitInitialState *gBattlePartyUnitInitialStates[50];
Quad *gSpriteBoxQuads[19];
u8 **gUnitAnimSets[489];
s8 *gSpellDescriptions[72], *gItemDescriptions[101], *gItemDescriptions2[101];
extern u8 *gStringTable[101];

extern MapTileModel sMapTileModels_801009bc[4], sMapTileModel_80100e9c;
extern u8 sFontGlyphBitmaps[156][9];
extern Quad gQuad_800fe53c, gQuad_800fe63c, gQuad_800fe65c;

#define DECLARE_SOURCE_TABLE(type, name, dims, address, size) \
    extern type name dims; \
    _Static_assert(sizeof(name) == size, #name " retail size");
PC_RETAIL_SOURCE_TABLES(DECLARE_SOURCE_TABLE)
#undef DECLARE_SOURCE_TABLE

/* Address and table width from the USA symbol map. */
#define EVENT_ANIMS(X) \
    X(800f2db4, 52) X(80101fc0, 56) X(80103f8c, 8) X(80103fd0, 8) X(80104034, 16) \
    X(801042a8, 92) X(8010488c, 112) X(80104f18, 72) X(801053cc, 64) \
    X(80105b10, 124) X(80105d00, 50) X(801063f4, 82)
#define DECLARE_ANIMS(addr, count) u8 *gAnimSet_##addr[count];
EVENT_ANIMS(DECLARE_ANIMS)
#undef DECLARE_ANIMS
#define REGISTER_ANIMS(addr, count) {0x##addr, count, gAnimSet_##addr},
static const struct AnimTable { uint32_t address; unsigned count; u8 **data; } eventAnims[] = {
    EVENT_ANIMS(REGISTER_ANIMS)
};
#undef REGISTER_ANIMS

typedef struct EvtEntityProperties {
    u8 **altAnims, **baseAnims;
    u8 stripIdxA, stripIdxB;
} EvtEntityProperties;
EvtEntityProperties *gEvtEntities[95];

static Quad spriteBox[17];           /* distinct from the three writable, aliased live quads */
static u8 **unitSlots;
static uint32_t unitStart;
static struct { uint32_t address; u8 **data; } unnamed[32];
static unsigned unnamedCount;
static u8 emptyString[] = "";
static const uint32_t unitTable = 0x800ea18c;
enum { RETAIL_UNITS = 144 };

void PC_RetailResetTables(void) {
    free(unitSlots);
    unitSlots = NULL;
    memset(gUnitAnimSets, 0, sizeof(gUnitAnimSets));
    for (unsigned i = 0; i < unnamedCount; ++i) free(unnamed[i].data);
    unnamedCount = 0;
    for (unsigned i = 0; i < 95; ++i) {
        free(gEvtEntities[i]);
        gEvtEntities[i] = NULL;
    }
}

static int ReadAnimPointers(u8 **out, unsigned count, uint32_t address) {
    for (unsigned i = 0; i < count; i++) {
        uint32_t pointer;
        if (!PC_RetailReadWord(address + 4 * i, &pointer)) return 0;
        out[i] = pointer ? PC_RetailAt(pointer, 1) : NULL;
        if (pointer && !out[i]) return 0;
    }
    return 1;
}

static int InitUnitAnims(void) {
    uint32_t sets[RETAIL_UNITS];
    unitStart = unitTable;
    for (unsigned i = 0; i < RETAIL_UNITS; i++) {
        if (!PC_RetailReadWord(unitTable + i * 4, &sets[i])) return 0;
        if (sets[i] && sets[i] < unitStart) unitStart = sets[i];
    }
    if ((unitStart & 3) || unitStart >= unitTable || unitTable - unitStart > 0x4000) return 0;
    unsigned count = (unitTable - unitStart) / 4;
    unitSlots = calloc(count, sizeof(*unitSlots));
    if (!unitSlots || !ReadAnimPointers(unitSlots, count, unitStart)) return 0;
    for (unsigned i = 0; i < RETAIL_UNITS; i++) {
        if (!sets[i]) continue;
        if ((sets[i] & 3) || sets[i] < unitStart || sets[i] >= unitTable) return 0;
        gUnitAnimSets[i] = unitSlots + (sets[i] - unitStart) / 4;
    }
    return 1;
}

static int InitBattle(void) {
    for (unsigned i = 0; i < 74; ++i) {
        uint32_t pointer;
        if (!PC_RetailReadWord(0x800fb374 + i * 4, &pointer)) return 0;
        gBattleEnemyUnitInitialStates[i] = (void *)PC_RetailAt(pointer, sizeof(BattleEnemyUnitInitialState));
        if (pointer && !gBattleEnemyUnitInitialStates[i]) return 0;
    }
    for (unsigned i = 0; i < 50; ++i) {
        uint32_t pointer;
        if (!PC_RetailReadWord(0x800fbaf0 + i * 4, &pointer)) return 0;
        gBattlePartyUnitInitialStates[i] = (void *)PC_RetailAt(pointer, sizeof(BattlePartyUnitInitialState));
        if (pointer && !gBattlePartyUnitInitialStates[i]) return 0;
    }
    return 1;
}

static int InitBoxes(void) {
    const uint32_t base = 0x800fe53c;
    if (!PC_RetailCopy(spriteBox, sizeof(spriteBox), base)) return 0;
    for (unsigned i = 0; i < 19; i++) {
        uint32_t pointer;
        if (!PC_RetailReadWord(0x800fe75c + i * 4, &pointer) || pointer < base ||
            pointer - base >= sizeof(spriteBox) || (pointer - base) % sizeof(Quad)) return 0;
        switch (pointer) {
        case 0x800fe53c: gSpriteBoxQuads[i] = &gQuad_800fe53c; break;
        case 0x800fe63c: gSpriteBoxQuads[i] = &gQuad_800fe63c; break;
        case 0x800fe65c: gSpriteBoxQuads[i] = &gQuad_800fe65c; break;
        default: gSpriteBoxQuads[i] = &spriteBox[(pointer - base) / sizeof(Quad)]; break;
        }
    }
    return 1;
}

static int IsUnnamed(uint32_t psx) {
    return psx >= 0x80101000 && psx < 0x80104000;
}

/* A pointer into gUnitAnimSets points at a slot of the outer table. Preserve the
 * original conversion used by the PC-generated event data for these aliases. */
static int FindNamedSet(uint32_t address, u8 ***data) {
    unsigned i, offset;
    for (i = 0; i < sizeof(eventAnims) / sizeof(eventAnims[0]); i++) {
        offset = address - eventAnims[i].address;
        if (!(offset & 3) && offset / 4 < eventAnims[i].count) {
            *data = eventAnims[i].data + offset / 4;
            return 1;
        }
    }
    offset = address - unitTable;
    if (!(offset & 3) && offset / 4 < RETAIL_UNITS) {
        *data = (u8 **)(void *)(gUnitAnimSets + offset / 4);
        return 1;
    }
    for (i = 0; i < RETAIL_UNITS; i++) {
        if (gUnitAnimSets[i] && address == unitStart + 4u * (gUnitAnimSets[i] - unitSlots)) {
            *data = gUnitAnimSets[i];
            return 1;
        }
    }
    return 0;
}

static unsigned UnnamedLength(uint32_t address) {
    unsigned count = 0;
    for (; count < 256; ++count) {
        uint32_t pointer;
        if (!PC_RetailReadWord(address + count * 4, &pointer) || (pointer && !IsUnnamed(pointer)))
            break;
    }
    return count;
}

static int ResolveSet(uint32_t address, u8 ***out) {
    *out = NULL;
    if (!address || FindNamedSet(address, out) || !IsUnnamed(address)) return 1;
    for (unsigned i = 0; i < unnamedCount; i++) {
        if (unnamed[i].address == address) { *out = unnamed[i].data; return 1; }
    }
    unsigned count = UnnamedLength(address);
    if (unnamedCount == sizeof(unnamed) / sizeof(unnamed[0])) return 0;
    u8 **pointers = calloc(count ? count : 1, sizeof(*pointers));
    if (!pointers) return 0;
    if (!ReadAnimPointers(pointers, count, address)) { free(pointers); return 0; }
    unnamed[unnamedCount].address = address;
    unnamed[unnamedCount++].data = pointers;
    *out = pointers;
    return 1;
}

static int InitEvents(void) {
    for (unsigned i = 0; i < sizeof(eventAnims) / sizeof(eventAnims[0]); i++) {
        const struct AnimTable *table = &eventAnims[i];
        if (!ReadAnimPointers(table->data, table->count, table->address)) return 0;
    }
    for (unsigned i = 0; i < 95; i++) {
        uint32_t address;
        EvtEntityProperties records[40];
        unsigned count = 0;
        if (!PC_RetailReadWord(0x8010308c + i * 4, &address)) return 0;
        if (!address) continue;
        for (; count < sizeof(records) / sizeof(records[0]); count++, address += 12) {
            uint32_t alt, base;
            const unsigned char *record = PC_RetailAt(address, 12);
            u8 **unused;
            if (!record || !PC_RetailReadWord(address, &alt) || !PC_RetailReadWord(address + 4, &base))
                return 0;
            if (base && !IsUnnamed(base) && !FindNamedSet(base, &unused)) break;
            EvtEntityProperties *out = &records[count];
            if (!ResolveSet(alt, &out->altAnims) || !ResolveSet(base, &out->baseAnims)) return 0;
            out->stripIdxA = record[8];
            out->stripIdxB = record[9];
        }
        if (count) {
            gEvtEntities[i] = malloc(count * sizeof(*records));
            if (!gEvtEntities[i]) return 0;
            memcpy(gEvtEntities[i], records, count * sizeof(*records));
        }
    }
    return 1;
}

static int LoadString(uint32_t address, u8 **out) {
    uint32_t pointer;
    if (!PC_RetailReadWord(address, &pointer)) return 0;
    *out = pointer ? PC_RetailAt(pointer, 1) : NULL;
    if (!pointer) return 1;
    return *out && memchr(*out, 0, PC_RETAIL_LOAD_BYTES - (pointer - PC_RETAIL_LOAD_ADDR));
}

static int InitText(void) {
    for (unsigned i = 0; i < 100; i++) {
        if (!LoadString(0x8010102c + i * 4, &gStringTable[i])) return 0;
        if (!gStringTable[i]) gStringTable[i] = emptyString;
    }
    gStringTable[100] = emptyString;
    for (unsigned i = 0; i < 101; i++) {
        u8 *text, *text2;
        if (!LoadString(0x800ef3d8 + i * 4, &text) || !LoadString(0x800ef56c + i * 4, &text2)) return 0;
        gItemDescriptions[i] = (s8 *)text;
        gItemDescriptions2[i] = (s8 *)text2;
    }
    for (unsigned i = 0; i < 72; i++) {
        u8 *text;
        if (!LoadString(0x800ee9f8 + i * 4, &text)) return 0;
        gSpellDescriptions[i] = (s8 *)text;
    }
    return 1;
}

int PC_RetailInitTables(void) {
#define COPY_SOURCE_TABLE(type, name, dims, address, size) \
    if (!PC_RetailCopy(name, size, address)) return 0;
    PC_RETAIL_SOURCE_TABLES(COPY_SOURCE_TABLE)
#undef COPY_SOURCE_TABLE
    return InitBattle() && InitUnitAnims() && InitBoxes() && InitEvents() && InitText() &&
           PC_RetailCopy(sMapTileModels_801009bc, sizeof(sMapTileModels_801009bc), 0x801009bc) &&
           PC_RetailCopy(&sMapTileModel_80100e9c, sizeof(sMapTileModel_80100e9c), 0x80100e9c) &&
           PC_RetailCopy(sFontGlyphBitmaps, 128 * 9, 0x801012e4);
}
