#ifndef VH_PC_FPS_GEOMETRY_H
#define VH_PC_FPS_GEOMETRY_H

#include "pc_vita_fps.h"

typedef struct {
    float rotation[3][3], translation[3];
    float focal, offsetX, offsetY, nextFocal, nextX, nextY;
} PcFpsProjection;

static inline int PC_FpsAngleDelta(int a, int b) {
    return (int)(((unsigned)b - (unsigned)a + 2048u) & 4095u) - 2048;
}

/* Return 1 for motion, 2 for an unchanged camera, or 0 for a cut or
 * invalid projection. Invert the old matrix to include map scaling. */
static inline int PC_FpsProjection(const PcFpsCamera *a, const PcFpsCamera *b, PcFpsProjection *out) {
    int yaw = PC_FpsAngleDelta(a->yaw, b->yaw), pitch = PC_FpsAngleDelta(a->pitch, b->pitch);
    if (a->focal <= 0 || b->focal <= 0 || b->focal > 2 * a->focal || a->focal > 2 * b->focal ||
        yaw < -240 || yaw > 240 || pitch < -112 || pitch > 112) return 0;
    int changed = yaw || pitch || a->focal != b->focal || a->offsetX != b->offsetX || a->offsetY != b->offsetY;
    float inverse[3][3];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            int k = (j + 1) % 3, l = (j + 2) % 3;
            int m = (i + 1) % 3, n = (i + 2) % 3;
            inverse[i][j] = a->rotation[k][m] * a->rotation[l][n] - a->rotation[k][n] * a->rotation[l][m];
            changed |= a->rotation[i][j] != b->rotation[i][j];
        }
        changed |= a->translation[i] != b->translation[i];
    }
    if (!changed) return 2;
    float det = a->rotation[0][0] * inverse[0][0] +
                a->rotation[0][1] * inverse[1][0] + a->rotation[0][2] * inverse[2][0];
    if (det < 0.05f) return 0;
    float scale = 1.0f / det;
    out->focal = a->focal;
    out->offsetX = a->offsetX;
    out->offsetY = a->offsetY;
    out->nextFocal = b->focal;
    out->nextX = b->offsetX;
    out->nextY = b->offsetY;
    for (int i = 0; i < 3; ++i) {
        out->translation[i] = b->translation[i];
        for (int j = 0; j < 3; ++j) {
            float r = 0;
            for (int k = 0; k < 3; ++k) r += b->rotation[i][k] * inverse[k][j] * scale;
            out->rotation[i][j] = r;
            out->translation[i] -= r * a->translation[j];
        }
        if (out->translation[i] < -320 || out->translation[i] > 320) return 0;
    }
    return 1;
}

/* Reproject the older geometry through the newer camera and take the
 * screen-space midpoint. Depth belongs to the older pose. */
static inline int PC_FpsMidpoint(const PcFpsProjection *p, float x, float y, float depth,
                                 float *outX, float *outY) {
    if (depth <= p->focal * 0.5f) return 0;
    const float v[] = {(x - p->offsetX) * depth / p->focal,
                       (y - p->offsetY) * depth / p->focal, depth};
    float q[3];
    for (int i = 0; i < 3; ++i)
        q[i] = p->translation[i] + p->rotation[i][0] * v[0] +
               p->rotation[i][1] * v[1] + p->rotation[i][2] * v[2];
    if (q[2] <= p->nextFocal * 0.5f) return 0;
    float dx = (p->nextX + p->nextFocal * q[0] / q[2] - x) * 0.5f;
    float dy = (p->nextY + p->nextFocal * q[1] / q[2] - y) * 0.5f;
    if (!(dx >= -192 && dx <= 192 && dy >= -192 && dy <= 192)) return 0;
    *outX = x + dx;
    *outY = y + dy;
    return 1;
}

static inline double PC_FpsSubmitBy(double middle, double next, double presentCost) {
    double latest = next - presentCost - 3.0;
    return latest < middle + 4.0 ? latest : middle + 4.0;
}

static inline double PC_FpsSlot(double deadline, double period, double lastPresent, double *phase) {
    double delay = lastPresent - (deadline - 2.0 * period);
    if (delay >= 0 && delay <= 12.0)
        *phase += ((delay < 5.0 ? delay : 5.0) - *phase) * 0.125;
    return deadline - period + *phase;
}

static inline int PC_FpsHasBudget(double now, double middle, double next, double cost) {
    double latest = PC_FpsSubmitBy(middle, next, 0);
    return middle <= latest && now + cost <= latest;
}

static inline int PC_FpsHalfStep(int older, int newer) {
    return older + (newer - older) / 2;
}

#endif
