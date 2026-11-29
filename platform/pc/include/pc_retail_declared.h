#ifndef PC_RETAIL_DECLARED_H
#define PC_RETAIL_DECLARED_H

#include <stdint.h>

#ifdef VH_RUNTIME_FINAL_DATA
/* A relocated native destination plus the exact source span. This ELF set is
 * also usable from a function's static declarations, without lazy initialization. */
typedef struct PcRetailDeclaredTable {
    void *destination;
    uint32_t originalAddress, bytes;
} PcRetailDeclaredTable;

#define PC_RETAIL_COPY_ON_SETUP(name, psx, width) \
    _Static_assert(sizeof(name) == (width), #name " retail layout"); \
    static const PcRetailDeclaredTable pc_retail_copy_##name \
        __attribute__((used, section("vh_retail_tables"), aligned(__alignof__(PcRetailDeclaredTable)))) = \
        { &(name), (psx), (width) }
#endif

#endif
