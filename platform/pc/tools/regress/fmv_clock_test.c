#include <assert.h>
#include <stdio.h>
#include "pc_fmv_clock.h"

int main(void) {
    for (int frame = 1; frame <= 4500; ++frame) {
        uint64_t pts = (uint64_t)(frame - 1) * 1000 / 15;
        assert(PC_FmvMovieTimeMs(frame, 0) == pts);
        assert(PC_FmvFrameAction(pts, PC_FmvMovieTimeMs(frame, 0)) == PC_FMV_SHOW);
        assert(PC_FmvFrameAction(PC_FmvMovieTimeMs(frame + 1, 0),
                                 PC_FmvMovieTimeMs(frame, 3)) == PC_FMV_WAIT);
    }
    assert(PC_FmvFrameAction(108, 100) == PC_FMV_SHOW);
    assert(PC_FmvFrameAction(109, 100) == PC_FMV_WAIT);
    assert(PC_FmvFrameAction(100, 200) == PC_FMV_SHOW);
    assert(PC_FmvFrameAction(100, 201) == PC_FMV_DROP);
    assert(PC_FmvFrameAction(0, UINT64_MAX) == PC_FMV_DROP);
    assert(PC_FmvFrameAction(UINT64_MAX, 0) == PC_FMV_WAIT);
    puts("FMV cadence, held early frames and late-frame boundaries PASS");
    return 0;
}
