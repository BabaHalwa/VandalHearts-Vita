#ifndef VH_PC_VITA_WIDE_GEOMETRY_H
#define VH_PC_VITA_WIDE_GEOMETRY_H

enum {
    WIDE_WIDTH = 854, WIDE_HEIGHT = 480, WIDE_WING = 107,
    WIDE_LOW_WING = 53,
    WIDE_PANEL_W = 960, WIDE_PANEL_H = 544, WIDE_DST_Y = 2,
    WIDE_DST_H = 540, WIDE_DST_WING = 120, WIDE_DST_CENTER = 720
};

static inline int PC_VitaWideWingPixels(int scale) {
    return scale == 2 ? WIDE_WING : WIDE_LOW_WING;
}

/* The affine vertex program normalizes a 320x240 logical viewport. Map
 * its x input to the wider aperture and keep its y input untouched. */
static inline float PC_VitaWideShaderX(float x) {
    return (x + WIDE_WING * 0.5f) * (640.0f / WIDE_WIDTH);
}

static inline int PC_VitaWideHitsWing(int left, int top, int right, int bottom) {
    return bottom >= 0 && top < 240 &&
           ((left < 0 && right >= -54) || (right >= 320 && left < 374));
}

/* Objf405 emits four columns beginning at -scroll. Its fourth column
 * already covers the right extension. Repeat the first column to the left. */
static inline int PC_VitaWidePanoramaFirst(int left) {
    return left >= -127 && left <= 0;
}

enum { WIDE_PANORAMA_PERIOD = 128 };

/* Translate the affine U plane along with the half-pixel coverage shift. */
static inline int PC_VitaPanoramaUvShift(int span, int one) {
    return span * (one / (2 * WIDE_PANORAMA_PERIOD));
}

#endif
