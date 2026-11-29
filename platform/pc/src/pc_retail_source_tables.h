#ifndef PC_RETAIL_SOURCE_TABLES_H
#define PC_RETAIL_SOURCE_TABLES_H

#include "audio.h"
#include "battle.h"
#include "field.h"
#include "units.h"

/* Named data definitions in decompiled source that were byte-matched against
 * the USA executable. These stay writable where the existing game expects it. */
#define PC_RETAIL_SOURCE_TABLES(X) \
    X(XaProperties, gXaProperties, [188], 0x80107e10, 3008) \
    X(u8, gAdvantage, [49][49], 0x800f16e4, 2401) \
    X(BigInt, gExperienceLevels, [113], 0x800f2134, 1808) \
    X(s8, gItemNames, [139][13], 0x800eb404, 1807) \
    X(SfxProperties, gSfxProperties, [269], 0x801077c0, 1614) \
    X(s32, gSeqDataOffsets, [39][8], 0x8010700c, 1248) \
    X(s8, gUnitTypeNames, [86][11], 0x800eb050, 946) \
    X(s16, gSeqTaggedIDs, [38][8], 0x801074ec, 608) \
    X(u8, gClassAdvancementNames, [18][17], 0x801f6a34, 306) \
    X(HiddenItem, gMapHiddenItems, [BATTLE_CT][2], 0x800f2894, 264) \
    X(s16, gTownPortraitSets, [10][13], 0x801f6c3c, 260) \
    X(s16, gVolumeCurve, [128], 0x80106efc, 256) \
    X(s8, gCharacterNames, [35][7], 0x800eaf58, 245) \
    X(u8, gLevelDisparityBonus, [160], 0x800f205c, 160) \
    X(s16, gSpellSounds, [72], 0x80101a34, 144) \
    X(s16, gSpellSounds2, [72], 0x80101ac4, 144) \
    X(BVectorZXY, gMapCursorStartingPos, [BATTLE_CT], 0x800f5300, 132) \
    X(s16, gDojoPortraitSet, [62], 0x801f6bc0, 124)

#endif
