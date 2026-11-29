#ifndef VH_PC_ATLAS_INDEX_H
#define VH_PC_ATLAS_INDEX_H

#include <stdint.h>
#include <string.h>

enum { PC_ATLAS_ENTRIES = 1024, PC_ATLAS_BUCKETS = 2048 };

typedef struct {
    uint16_t next, prev, bucket;
    uint8_t recent;
} PcAtlasLink;

typedef struct {
    uint16_t head[PC_ATLAS_BUCKETS];
    PcAtlasLink link[PC_ATLAS_ENTRIES + 1]; /* 0 is the null link */
    unsigned used, live, hand, free, limit;
} PcAtlasIndex;

static inline unsigned PC_AtlasBucket(unsigned page, unsigned clut, unsigned rgb,
                                      uint32_t window, unsigned blend) {
    uint32_t h = page * 0x9e3779b9u ^ clut * 0x85ebca6bu ^
                 rgb * 0xc2b2ae35u ^ window ^ blend * 0x27d4eb2du;
    h ^= h >> 16;
    h *= 0x7feb352du;
    return (h ^ (h >> 15)) & (PC_ATLAS_BUCKETS - 1);
}

static inline void PC_AtlasClearIndex(PcAtlasIndex *index) {
    unsigned limit = index->limit;
    memset(index, 0, sizeof(*index));
    index->limit = limit;
}

static inline void PC_AtlasRemove(PcAtlasIndex *index, unsigned slot) {
    PcAtlasLink *link = &index->link[slot];
    if (link->prev) index->link[link->prev].next = link->next;
    else index->head[link->bucket] = link->next;
    if (link->next) index->link[link->next].prev = link->prev;
    *link = (PcAtlasLink){.next = index->free};
    index->free = slot;
    index->live--;
}

/* The index owns metadata only. Dropping a slot never permits reusing the
 * texture rectangle that it named. The shelf owner retires storage separately. */
static inline unsigned PC_AtlasInsert(PcAtlasIndex *index, unsigned bucket, int *evicted) {
    *evicted = 0;
    if (!index->free && index->used == index->limit) {
        unsigned slot;
        do {
            if (++index->hand > index->used) index->hand = 1;
            slot = index->hand;
            if (!index->link[slot].recent) break;
            index->link[slot].recent = 0;
        } while (1);
        PC_AtlasRemove(index, slot);
        *evicted = 1;
    }
    unsigned slot;
    if (index->free) {
        slot = index->free;
        index->free = index->link[slot].next;
    } else {
        slot = ++index->used;
    }
    unsigned next = index->head[bucket];
    index->link[slot] = (PcAtlasLink){.next = next, .bucket = bucket, .recent = 1};
    if (next) index->link[next].prev = slot;
    index->head[bucket] = slot;
    index->live++;
    return slot;
}

static inline int PC_AtlasContains(int x, int y, int w, int h, int qx, int qy, int qw, int qh) {
    return x <= qx && y <= qy && x + w >= qx + qw && y + h >= qy + qh;
}

static inline int PC_AtlasPlace(unsigned edge, unsigned w, unsigned h,
                                unsigned *x, unsigned *y, unsigned *rowHeight) {
    if (edge < 4 || w > edge - 4 || h > edge - 4) return 0;
    if (*x + w > edge) {
        *y += *rowHeight;
        *x = 4;
        *rowHeight = 0;
    }
    return *y + h <= edge;
}

#endif
