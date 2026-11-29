#ifndef VH_PC_VITA_HIRES_H
#define VH_PC_VITA_HIRES_H

#include <stdint.h>
#include "PsyQ/libgpu.h"

/* Clip in PS1 VRAM coordinates before mapping a damage rectangle to 2x. */
static inline int PC_VitaHiResClipDamage(const RECT *page, const RECT *damage, RECT *clipped) {
    if (!damage) {
        *clipped = *page;
        return 1;
    }
    int x = damage->x > page->x ? damage->x : page->x;
    int y = damage->y > page->y ? damage->y : page->y;
    int right = damage->x + damage->w;
    int bottom = damage->y + damage->h;
    if (right > page->x + page->w) right = page->x + page->w;
    if (bottom > page->y + page->h) bottom = page->y + page->h;
    if (right <= x || bottom <= y) return 0;
    *clipped = (RECT){x, y, right - x, bottom - y};
    return 1;
}

static inline void PC_VitaHiResWriteCell(uint32_t *cell, unsigned pitch, uint32_t abgr) {
    cell[0] = cell[1] = cell[pitch] = cell[pitch + 1] = abgr;
}

#endif
