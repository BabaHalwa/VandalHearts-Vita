#include "pc_retail.h"
#include "pc_retail_digest.h"
#include "pc_retail_declared.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { RAW_SECTOR = 2352, SECTOR_DATA = 24, BOOT_LBA = 23,
       EXE_BYTES = PC_RETAIL_SECTOR_BYTES + PC_RETAIL_LOAD_BYTES };

static unsigned char *image;
unsigned char pc_kanji_charset2[PC_RETAIL_FONT_BYTES];

static uint32_t ReadLE32(const unsigned char *bytes) {
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
           (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

unsigned char *PC_RetailAt(uint32_t address, size_t size) {
    if (!image || address < PC_RETAIL_LOAD_ADDR) return NULL;
    uint32_t offset = address - PC_RETAIL_LOAD_ADDR;
    if (offset > PC_RETAIL_LOAD_BYTES || size > PC_RETAIL_LOAD_BYTES - offset) return NULL;
    return image + PC_RETAIL_SECTOR_BYTES + offset;
}

int PC_RetailCopy(void *target, size_t size, uint32_t address) {
    const unsigned char *source = PC_RetailAt(address, size);
    if (!source) return 0;
    memcpy(target, source, size);
    return 1;
}

int PC_RetailReadWord(uint32_t address, uint32_t *word) {
    const unsigned char *bytes = PC_RetailAt(address, 4);
    if (!bytes) return 0;
    *word = ReadLE32(bytes);
    return 1;
}

static int IsDataSector(const unsigned char raw[RAW_SECTOR]) {
    static const unsigned char sync[] = {0,255,255,255,255,255,255,255,255,255,255,0};
    return !memcmp(raw, sync, sizeof(sync)) && raw[15] == 2 &&
           !memcmp(raw + 16, raw + 20, 4) && !(raw[18] & 0x20);
}

static const char *ReadBootExecutable(const char *path, PC_RetailProgress progress) {
    static const uint32_t expected[] = {
        0x351daaf3,0x37cdfd4c,0x00e8abde,0x694f6d0d,0xcbc8b3dc,0xd5e69a41,0x1f6d30b8,0x446dfbb4,
    };
    unsigned char raw[RAW_SECTOR];
    const unsigned char *sector = raw + SECTOR_DATA;
    enum { BURST = 32, EXE_SECTORS = EXE_BYTES / PC_RETAIL_SECTOR_BYTES };
    unsigned char *batch = NULL;
    FILE *disc = fopen(path, "rb");
    const char *error = "Could not open the original USA disc BIN.";
    if (!disc) return error;
    error = "Invalid Mode 2 USA BIN or incomplete ISO volume. Re-copy the full game disc.";
    if (fseek(disc, 0, SEEK_END) != 0) goto done;
    long size = ftell(disc);
    if (size <= 0 || size % RAW_SECTOR || fseek(disc, 16 * RAW_SECTOR, SEEK_SET) ||
        fread(raw, 1, RAW_SECTOR, disc) != RAW_SECTOR || !IsDataSector(raw) ||
        memcmp(sector, "\x01" "CD001" "\x01", 7) ||
        ReadLE32(sector + 80) < BOOT_LBA + EXE_BYTES / PC_RETAIL_SECTOR_BYTES ||
        ReadLE32(sector + 80) > (unsigned long)size / RAW_SECTOR ||
        fseek(disc, BOOT_LBA * RAW_SECTOR, SEEK_SET)) goto done;
    error = "Could not allocate memory for the USA executable.";
    image = malloc(EXE_BYTES);
    batch = malloc(BURST * RAW_SECTOR);
    if (!image || !batch) goto done;
    error = "Could not read all USA boot executable sectors. Re-copy the original BIN.";
    for (unsigned i = 0; i < EXE_SECTORS; i += BURST) {
        unsigned count = EXE_SECTORS - i < BURST ? EXE_SECTORS - i : BURST;
        if (fread(batch, RAW_SECTOR, count, disc) != count) goto done;
        for (unsigned j = 0; j < count; ++j) {
            const unsigned char *source = batch + j * RAW_SECTOR;
            if (!IsDataSector(source)) goto done;
            memcpy(image + (i + j) * PC_RETAIL_SECTOR_BYTES,
                   source + SECTOR_DATA, PC_RETAIL_SECTOR_BYTES);
        }
        if (progress && i % (4 * BURST) == 0)
            progress("READING USA GAME DATA", 5 + ((i + count) * 65u) / EXE_SECTORS);
    }
    if (progress) progress("VERIFYING USA GAME DATA", 72);
    error = "Unsupported or modified SLUS-00447 executable. Use the original supported USA BIN.";
    if (!memcmp(image, "PS-X EXE", 8) && ReadLE32(image + 0x18) == PC_RETAIL_LOAD_ADDR &&
        ReadLE32(image + 0x1c) == PC_RETAIL_LOAD_BYTES && RetailDigestMatches(image, EXE_BYTES, expected))
        error = NULL;
done:
    free(batch);
    fclose(disc);
    if (error) { free(image); image = NULL; }
    return error;
}

static int ReadFont(const char *directory) {
    static const char *const filenames[] = {"KROMDAT.BIN", "scph5501.bin"};
    static const uint32_t expected[] = {
        0x19b1dd83,0x9020e62a,0x8a0f6dfc,0x673c320d,0xa36105d9,0xbc9bbce8,0x76aa151b,0x7bd927a7,
    };
    char path[1024];
    int attempted = 0;
    for (unsigned i = 0; i < sizeof(filenames) / sizeof(filenames[0]); i++) {
        int n = snprintf(path, sizeof(path), "%s/%s", directory, filenames[i]);
        if (n < 0 || (size_t)n >= sizeof(path)) return -1;
        FILE *file = fopen(path, "rb");
        if (!file) continue;
        attempted = 1;
        long size = fseek(file, 0, SEEK_END) ? -1 : ftell(file);
        long offset = size == 512 * 1024 ? 0x66000 : 0;
        int ok = size >= offset + (long)sizeof(pc_kanji_charset2) && !fseek(file, offset, SEEK_SET) &&
                 fread(pc_kanji_charset2, 1, sizeof(pc_kanji_charset2), file) == sizeof(pc_kanji_charset2);
        fclose(file);
        if (ok && RetailDigestMatches(pc_kanji_charset2, sizeof(pc_kanji_charset2), expected)) return 1;
    }
    return attempted ? -1 : 0;
}

#ifdef VH_RUNTIME_FINAL_DATA
static int InitDeclaredTables(void) {
    extern const PcRetailDeclaredTable __start_vh_retail_tables[], __stop_vh_retail_tables[];
    const PcRetailDeclaredTable *entry;
    for (entry = __start_vh_retail_tables; entry != __stop_vh_retail_tables; ++entry)
        if (!PC_RetailCopy(entry->destination, entry->bytes, entry->originalAddress)) return 0;
    return 1;
}
#endif

const char *PC_RetailLoad(const char *discPath, const char *dataDir, PC_RetailProgress progress) {
    if (progress) progress("CHECKING GAME FILES", 0);
    const char *error = ReadBootExecutable(discPath, progress);
    if (error) return error;
    if (progress) progress("CHECKING ORIGINAL FONT FILE", 83);
    int font = ReadFont(dataDir);
    if (font < 0) error = "Invalid font data. Supply a compatible scph5501.bin BIOS or KROMDAT.BIN in the Vandal Hearts data directory.";
    else if (!font) error = "Missing original font. Copy scph5501.bin or KROMDAT.BIN to the Vandal Hearts data directory.";
    else {
        if (progress) progress("PREPARING NATIVE GAME TABLES", 93);
        if (
#ifdef VH_RUNTIME_FINAL_DATA
            !InitDeclaredTables() ||
#endif
            !PC_RetailInitStatic() || !PC_RetailInitTables()) {
            PC_RetailResetTables();
            error = "Could not initialize the native USA game data tables.";
        }
    }
    if (error) { free(image); image = NULL; return error; }
    if (progress) progress("GAME DATA READY", 100);
    return NULL;
}
