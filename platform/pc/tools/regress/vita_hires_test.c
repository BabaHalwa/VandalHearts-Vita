#include "pc_vita_hires.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
    const RECT bottom = {0, 272, 320, 240}, top = {0, 16, 320, 240};
    RECT clipped;
    assert(!PC_VitaHiResClipDamage(&bottom, &top, &clipped));
    assert(PC_VitaHiResClipDamage(&bottom, NULL, &clipped));
    assert(clipped.x == 0 && clipped.y == 272 && clipped.w == 320 && clipped.h == 240);
    assert(PC_VitaHiResClipDamage(&bottom, &(RECT){-3,270,5,5}, &clipped));
    assert(clipped.x == 0 && clipped.y == 272 && clipped.w == 2 && clipped.h == 3);
    assert(PC_VitaHiResClipDamage(&bottom, &(RECT){319,511,4,2}, &clipped));
    assert(clipped.x == 319 && clipped.y == 511 && clipped.w == 1 && clipped.h == 1);
    assert(!PC_VitaHiResClipDamage(&bottom, &(RECT){320,511,1,1}, &clipped));
    assert(!PC_VitaHiResClipDamage(&bottom, &(RECT){10,280,0,1}, &clipped));

    /* Preserve adjacent high-resolution edges, including their alpha, and
     * respect the mapped target's pitch rather than its logical width. */
    enum { PITCH = 12, HEIGHT = 6 };
    uint32_t surface[HEIGHT * PITCH];
    for (unsigned y = 0; y < HEIGHT; ++y)
        for (unsigned x = 0; x < PITCH; ++x)
            surface[y * PITCH + x] = 0xff010000u + y * PITCH + x;
    PC_VitaHiResWriteCell(&surface[2 * PITCH + 4], PITCH, 0x0018e708u);
    for (unsigned y = 0; y < HEIGHT; ++y)
        for (unsigned x = 0; x < PITCH; ++x) {
            uint32_t expected = y / 2 == 1 && x / 2 == 2
                ? 0x0018e708u : 0xff010000u + y * PITCH + x;
            assert(surface[y * PITCH + x] == expected);
        }
    puts("Vita 2x clipping and local mask-preserving patch PASS");
    return 0;
}
