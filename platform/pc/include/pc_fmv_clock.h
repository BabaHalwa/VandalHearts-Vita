#ifndef VH_PC_FMV_CLOCK_H
#define VH_PC_FMV_CLOCK_H

#include <stdint.h>

enum { PC_FMV_WAIT, PC_FMV_SHOW, PC_FMV_DROP };

/* Four original movie calls per 15 fps picture. Keep all engine counters
 * and completion decisions in libcd while polling between those pictures. */
static inline uint64_t PC_FmvMovieTimeMs(int frame, int subtick) {
    return ((uint64_t)(frame > 0 ? frame - 1 : 0) * 4 + subtick) * 1000 / 60;
}

static inline int PC_FmvFrameAction(uint64_t pts, uint64_t due) {
    if (pts > due && pts - due > 8) return PC_FMV_WAIT;
    if (due > pts && due - pts > 100) return PC_FMV_DROP;
    return PC_FMV_SHOW;
}
#endif
