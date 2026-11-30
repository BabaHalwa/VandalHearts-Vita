#include <assert.h>
#include <math.h>
#include "pc_fps_geometry.h"
#include "pc_vita_wide_geometry.h"

static void Near(float actual, float expected) {
    assert(fabsf(actual - expected) < 0.01f);
}

int main(void) {
    PcFpsCamera a = {
        .rotation = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}},
        .focal = 512, .offsetX = 160, .offsetY = 120,
        .yaw = 4095
    };
    PcFpsCamera b = a;
    PcFpsProjection p;
    float x, y;

    assert(PC_FpsProjection(&a, &b, &p) == 2);
    assert(PC_FpsAngleDelta(4095, 0) == 1);
    b.yaw = 0;
    b.translation[0] = 32;
    b.translation[1] = -8;
    assert(PC_FpsProjection(&a, &b, &p));

    /* The same pan moves near and far terrain by different amounts. */
    assert(PC_FpsMidpoint(&p, 100, 100, 512, &x, &y));
    Near(x, 116); Near(y, 96);
    assert(PC_FpsMidpoint(&p, 100, 100, 1024, &x, &y));
    Near(x, 108); Near(y, 98);
    assert(PC_FpsMidpoint(&p, -32, 100, 512, &x, &y));
    Near(x, -16); Near(y, 96);
    assert(!PC_FpsMidpoint(&p, 100, 100, 256, &x, &y));

    /* With an older camera offset, a small yaw still pivots about the
     * world instead of applying a uniform screen-space shift. */
    a.translation[2] = b.translation[2] = 600;
    b.translation[0] = b.translation[1] = 0;
    const float angle = 0.125f, c = cosf(angle), s = sinf(angle);
    b.rotation[0][0] = b.rotation[2][2] = c;
    b.rotation[0][2] = s;
    b.rotation[2][0] = -s;
    b.yaw = 81;
    assert(PC_FpsProjection(&a, &b, &p));
    assert(PC_FpsMidpoint(&p, 200, 120, 720, &x, &y));
    float worldX = 40.0f * 720 / 512;
    float endpoint = 160 + 512 * (c * worldX + s * 120) / (600 + c * 120 - s * worldX);
    Near(x, (200 + endpoint) * 0.5f);
    Near(y, 120);
    b.yaw = 300;
    assert(!PC_FpsProjection(&a, &b, &p));
    assert(PC_FpsHasBudget(8, 16.67, 33.33, 4));
    assert(!PC_FpsHasBudget(19, 16.67, 33.33, 4));
    assert(!PC_FpsHasBudget(8, 16.67, 33.33, 15));
    assert(PC_FpsHasBudget(17, 16.67, 33.33, 2));
    Near(PC_FpsSubmitBy(29, 33.33, 2), 28.33);
    assert(PC_FpsHalfStep(4, 8) == 6 && PC_FpsHalfStep(8, 4) == 6);
    assert(PC_FpsHalfStep(4, 5) == 4);

    a.translation[2] = 0;
    a.rotation[0][0] = 2;
    b = a;
    b.rotation[0][0] = 1;
    b.focal = 768;
    b.offsetY = 128;
    assert(PC_FpsProjection(&a, &b, &p) == 1);
    assert(PC_FpsMidpoint(&p, 200, 120, 768, &x, &y));
    Near(x, 195); Near(y, 124);
    assert(320 + 2 * PC_VitaWideWingPixels(1) == 426);
    assert(640 + 2 * PC_VitaWideWingPixels(2) == 854);
    double phase = 0;
    Near(PC_FpsSlot(100, 16.67, 89, &phase), 83.33);
    double slot = PC_FpsSlot(133.34, 16.67, 105, &phase);
    assert(slot >= 116.67 && slot < 118.0);
    assert(PC_FpsSubmitBy(slot, 133.34, 5.0) > slot);
}
