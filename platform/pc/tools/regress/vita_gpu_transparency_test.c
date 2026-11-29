#include "pc_raster.c"
#include <assert.h>

int HdRegionCount(void) { return 0; }
int HdReplaceCount(void) { return 0; }
const char *HdDumpDir(void) { return NULL; }
int HdAnyActive(void) { return 0; }
HdRegion *HdFindTriRegion(int page, int u0, int u1, int v0, int v1) {
    (void)page; (void)u0; (void)u1; (void)v0; (void)v1;
    return NULL;
}
void HdMaybeDump(int page, int clut, int u0, int u1, int v0, int v1) {
    (void)page; (void)clut; (void)u0; (void)u1; (void)v0; (void)v1;
}

static int BlendChannel(int fg, int bg, int mode) {
    int c;
    switch (mode) {
    case 0: c = (bg + fg) / 2; break;
    case 1: c = bg + fg; break;
    case 2: c = bg - fg; break;
    default: c = bg + fg / 4; break;
    }
    return c < 0 ? 0 : c > 31 ? 31 : c;
}

static unsigned Reference(unsigned fg, unsigned bg, int mode, int textured) {
    unsigned c = textured ? 0x8000 : 0;
    for (int shift = 0; shift < 15; shift += 5)
        c |= (unsigned)BlendChannel((fg >> shift) & 31, (bg >> shift) & 31, mode) << shift;
    return c;
}

enum { TEST_W = 64, TEST_H = 16 };
static unsigned short spanPixels[TEST_H][TEST_W];
static int spanMode;
static unsigned char spanHits[TEST_H][TEST_W];
static TextureSampler spanSampler;

static void DrawReferenceSpan(void *arg, int x, int y, int width,
                              u32 u, u32 v, u32 du, u32 dv) {
    (void)arg;
    assert(x >= 0 && x + width <= TEST_W && y >= 0 && y < TEST_H);
    for (int n = 0; n < width; n++, u += du, v += dv) {
        spanHits[y][x+n]++;
        unsigned texel = SampleTexture(&spanSampler, u >> 24, v >> 24);
        if (!texel) continue;
        unsigned short *pixel = &spanPixels[y][x+n];
        *pixel = texel & 0x8000 ? Reference(texel, *pixel, spanMode, 1) : texel;
    }
}

static void CheckTexturedCoverage(void) {
    RenderCtx ctx = {.clipW = TEST_W, .clipH = TEST_H, .scale = 1};
    static const RVert quads[][4] = {
        {{1,-3,0,0},{12,2,8,0},{-3,7,0,8},{7,12,8,8}},
        {{4,2,9,1},{22,5,0,0},{2,10,7,7},{20,13,2,6}},
        {{4,0,0,0},{26,2,9,2},{12,14,2,7},{12,14,2,7}},
        {{6,2,250,0},{37,2,266,0},{6,11,250,7},{37,11,266,7}},
        {{9,2,0,0},{24,6,11,0},{8,13,1,6},{9,2,5,2}},
        {{2,4,0,0},{6,4,4,0},{9,4,8,0},{15,4,12,0}},
    };
    spanSampler = PrepareSampler(&ctx, 8, 40);
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 64; x++) s_vram[y][512+x] = y & 1 ? 0x1032 : 0x3210;
    }
    for (spanMode = 0; spanMode < 4; spanMode++) {
        for (unsigned i = 0; i < sizeof(quads)/sizeof(*quads); i++) {
            const RVert *v = quads[i];
            for (int y = 0; y < TEST_H; y++)
                for (int x = 0; x < TEST_W; x++)
                    spanPixels[y][x] = s_vram[y][x] = 0xa441u + x * 0x81u + y * 0x23u;
            memset(spanHits, 0, sizeof(spanHits));
            PC_RasterTriangleSpans(&ctx, v[0], v[1], v[2], DrawReferenceSpan, NULL);
            PC_RasterTriangleSpans(&ctx, v[1], v[2], v[3], DrawReferenceSpan, NULL);
            FillQuad(&ctx, v[0], v[1], v[2], v[3], 128, 128, 128, 1, 8, 40, 1, spanMode);
            int overlap = 0, drawn = 0;
            for (int y = 0; y < TEST_H; y++)
                for (int x = 0; x < TEST_W; x++) {
                    assert(spanPixels[y][x] == s_vram[y][x]);
                    overlap += spanHits[y][x] > 1;
                    drawn += spanHits[y][x] != 0;
                }
            if (i == 4) assert(overlap > 0);
            if (i == 5) assert(drawn == 0);
        }
    }
}

typedef struct { int x, y; unsigned hits, u, v; } BoundarySample;

static void GetBoundarySample(void *arg, int x, int y, int width,
                              u32 u, u32 v, u32 du, u32 dv) {
    BoundarySample *sample = arg;
    if (y != sample->y || x > sample->x || sample->x >= x + width) return;
    sample->hits++;
    sample->u = (u + (sample->x - x) * du) >> 24;
    sample->v = (v + (sample->x - x) * dv) >> 24;
}

/* At (116,324), the first triangle of the opaque quad has ideal UV
 * (131,10.5). The PS1 DDA samples row 11. Row 10 can look identical after a
 * dark subtractive fade, so check the opaque write separately as well. */
static void CheckOpaqueTexelBoundary(void) {
    RenderCtx ctx = {.clipY = 272, .clipW = 320, .clipH = 240, .ofsY = 272, .scale = 1};
    const RVert a = {120, 37, 128, 0}, b = {128, 35, 143, 0};
    const RVert c = {112, 59, 128, 15}, d = {137, 52, 143, 15};
    const RVert top = {0, 0, 0, 0}, right = {320, 0, 0, 0};
    const RVert bottom = {0, 240, 0, 0}, corner = {320, 240, 0, 0};
    static const int captured[][4] = {{124,312,139,3}, {120,315,133,5}, {116,322,130,9}, {116,324,131,11}};
    for (unsigned i = 0; i < sizeof(captured)/sizeof(*captured); ++i) {
        BoundarySample sample = {.x=captured[i][0], .y=captured[i][1]};
        PC_RasterTriangleSpans(&ctx, a, b, c, GetBoundarySample, &sample);
        PC_RasterTriangleSpans(&ctx, b, c, d, GetBoundarySample, &sample);
        assert(sample.hits == 1 && sample.u == (unsigned)captured[i][2] && sample.v == (unsigned)captured[i][3]);
    }
    s_vram[0][641] = 0xf7de;
    s_vram[0][642] = 0xeed9;
    s_vram[10][352] = 0x2000;
    s_vram[11][352] = 0x1000;
    FillQuad(&ctx, a, b, c, d, 117, 117, 117, 1, 5, 40, 0, 0);
    assert(s_vram[324][116] == 0x6b7b);
    FillQuad(&ctx, top, right, bottom, corner, 215, 215, 215, 0, 0, 0, 1, 2);
    assert(s_vram[324][116] == 0x0021);
    s_vram[11][352] = s_vram[10][352];
    FillQuad(&ctx, a, b, c, d, 117, 117, 117, 1, 5, 40, 0, 0);
    assert(s_vram[324][116] == 0x6296);
    FillQuad(&ctx, top, right, bottom, corner, 215, 215, 215, 0, 0, 0, 1, 2);
    assert(s_vram[324][116] == 0);
}

typedef struct {
    RVert tri[3];
    long long uv[3][2], det, base[2];
    unsigned pixels;
} AffineCheck;

static void CompareAffineSpan(void *arg, int x, int y, int width, u32 u, u32 v, u32 du, u32 dv) {
    AffineCheck *test = arg;
    const RVert *a = &test->tri[0], *b = &test->tri[1], *c = &test->tri[2];
    for (int i = 0; i < width; ++i, u += du, v += dv) {
        long long weights[] = {
            (long long)(b->x-x-i)*(c->y-y)-(long long)(b->y-y)*(c->x-x-i),
            (long long)(c->x-x-i)*(a->y-y)-(long long)(c->y-y)*(a->x-x-i), 0
        };
        weights[2] = test->det - weights[0] - weights[1];
        const unsigned accumulators[] = {u, v};
        for (int axis = 0; axis < 2; ++axis) {
            long long sum = 0;
            double varying = 0;
            for (int j = 0; j < 3; ++j) {
                sum += weights[j] * test->uv[j][axis];
                /* Quantize the tile-relative interpolation like the GXM shader.
                 * This validates the representation and arithmetic on the host.
                 * The startup pixel check validates the actual GPU interpolator. */
                float vertex = (test->uv[j][axis] - test->base[axis]) / 4194304.0f;
                varying += vertex * (weights[j] / (double)test->det);
            }
            assert(sum % test->det == 0);
            long long fixed = sum / test->det;
            assert((u32)((unsigned)fixed << 12) == accumulators[axis]);
            long long shader = (long long)((float)varying * 4194304.0f + 0.5f) + test->base[axis];
            assert(shader == fixed);
        }
        ++test->pixels;
    }
}

static void CheckAffineInterpolation(void) {
    static const RVert triangles[][3] = {
        {{120,37,128,0},{128,35,143,0},{112,59,128,15}},
        {{128,35,143,0},{112,59,128,15},{137,52,143,15}},
        {{155,21,39,25},{182,27,20,25},{149,42,39,8}},
        {{-6,12,254,240},{68,5,271,225},{7,77,246,263}},
        {{13,11,100,120},{13,41,121,86},{18,30,99,95}}
    };
    RenderCtx ctx = {.clipW=320, .clipH=240, .scale=1};
    for (unsigned i = 0; i < sizeof(triangles)/sizeof(*triangles); ++i) {
        AffineCheck test = {0};
        memcpy(test.tri, triangles[i], sizeof(test.tri));
        assert(PC_RasterTriangleUv(test.tri, test.uv));
        const RVert *a = &test.tri[0], *b = &test.tri[1], *c = &test.tri[2];
        test.det = (b->x-a->x)*(c->y-a->y) - (b->y-a->y)*(c->x-a->x);
        for (int axis = 0; axis < 2; ++axis) {
            long long min = test.uv[0][axis];
            for (int j = 1; j < 3; ++j)
                if (test.uv[j][axis] < min) min = test.uv[j][axis];
            test.base[axis] = (min / PC_RASTER_UV_ONE - 1) * PC_RASTER_UV_ONE;
        }
        PC_RasterTriangleSpans(&ctx, *a, *b, *c, CompareAffineSpan, &test);
        assert(test.pixels);
    }
    /* At a texel boundary, exact quantization must distinguish the adjacent
     * DDA lattice points rather than adding a sampler bias in texels. */
    for (int delta = -1; delta <= 1; ++delta) {
        const int boundary = 127 * PC_RASTER_UV_ONE;
        float uv = (boundary + delta) / 4194304.0f;
        int fixed = (int)(uv * 4194304.0f + 0.5f);
        assert(fixed == boundary + delta);
        assert(fixed / PC_RASTER_UV_ONE == (delta < 0 ? 126 : 127));
    }
}

static void CheckDialoguePortrait(void) {
    /* Captured US opening dialogue FT4s: speaking phases 638 and 640,
     * blink layer 1571, and mirrored speaking phase 2361. Keep original
     * XY/UV and remap the pages to a palette with distinct adjacent texels. */
    static const RVert layers[][4] = {
        {{42,57,192,0}, {57,57,207,0}, {42,73,192,16}, {57,73,207,16}},
        {{42,57,208,0}, {57,57,223,0}, {42,73,208,16}, {57,73,223,16}},
        {{42,33,80,0}, {57,33,95,0}, {42,49,80,16}, {57,49,95,16}},
        {{269,194,144,0}, {254,194,159,0}, {269,210,144,16}, {254,210,159,16}},
    };
    const RenderCtx ctx = {.clipW = 320, .clipH = 240, .scale = 1};
    for (int y = 0; y < 16; y++)
        for (int u = 0; u < 64; u++) s_vram[y][512 + u] = 0x3210;
    s_vram[0][640] = 0;
    s_vram[0][641] = 0x801f;
    s_vram[0][642] = 0x03e0;
    s_vram[0][643] = 0x7c00;
    TextureSampler sampler = PrepareSampler(&ctx, 8, 40);
    for (unsigned layer = 0; layer < sizeof(layers) / sizeof(*layers); layer++) {
        const RVert *v = layers[layer];
        int mirrored = v[0].x > v[1].x;
        int left = v[mirrored].x, right = v[!mirrored].x;
        for (int y = v[0].y; y < v[3].y; y++)
            for (int x = left; x < right; x++)
                s_vram[y][x] = 0x1234;
        FillQuad(&ctx, v[0], v[1], v[2], v[3], 128, 128, 128, 1, 8, 40, 0, 0);
        unsigned legacyUvChanges = 0;
        for (int y = v[0].y; y < v[3].y; y++)
            for (int x = left; x < right; x++) {
                BoundarySample sample = {.x = x, .y = y};
                PC_RasterTriangleSpans(&ctx, v[0], v[1], v[2], GetBoundarySample, &sample);
                PC_RasterTriangleSpans(&ctx, v[1], v[2], v[3], GetBoundarySample, &sample);
                assert(sample.hits == 1);
                int u = v[0].u + (mirrored ? v[0].x - x : x - v[0].x);
                assert(sample.u == (unsigned)u);
                assert(sample.v == (unsigned)(y - v[0].y));
                unsigned texel = SampleTexture(&sampler, sample.u, sample.v);
                assert(s_vram[y][x] == (texel ? texel & 0x7fff : 0x1234));
                /* Direct and mirrored affine paths both put the native
                 * texel center at x+0.5 before doubling the target. */
                legacyUvChanges += (unsigned)(u + (mirrored ? 0.75 : 0.25)) != sample.u;
            }
        /* These packets have unit UV slopes. Coverage still moves one
         * HD sample right/down compared with the native cell boundaries. */
        assert(!legacyUvChanges);
        unsigned coverageChanges = 0;
        for (int y = 2 * v[0].y; y <= 2 * v[3].y; y++)
            for (int x = 2 * left; x <= 2 * right; x++) {
                double sx = (x + 0.5) / 2, sy = (y + 0.5) / 2;
                int native = sx < right && sy < v[3].y;
                int legacy = sx >= left + 0.5 && sy >= v[0].y + 0.5 &&
                             sx < right + 0.5 && sy < v[3].y + 0.5;
                coverageChanges += native != legacy;
            }
        assert(coverageChanges == 122);
    }
}

int main(void) {
    RenderCtx ctx = {.clipW = 320, .clipH = 240, .scale = 1};
    const RVert a = {0, 0, 0, 0}, b = {4, 0, 4, 0}, c = {0, 1, 0, 0}, d = {4, 1, 4, 0};
    const unsigned bg = 0xa441;
    /* CLUT order: clear, opaque, STP black and STP non-black. */
    s_vram[0][512] = 0x3210;
    s_vram[0][641] = 0x001f;
    s_vram[0][642] = 0x8000;
    s_vram[0][643] = 0xd7e8;

    for (int mode = 0; mode < 4; mode++) {
        for (unsigned f = 0; f < 32; f++) {
            for (unsigned b = 0; b < 32; b++) {
                const unsigned fg = 0xfc00u | (f << 5) | (31 - f);
                const unsigned bg = (b << 10) | ((31 - b) << 5) | b;
                for (int textured = 0; textured < 2; textured++)
                    for (int mask = 0; mask < 2; mask++)
                        assert(BlendG1(fg, bg | (mask << 15), mode, textured) ==
                               Reference(fg, bg, mode, textured));
            }
        }
        for (int x = 0; x < 5; x++) s_vram[0][x] = bg;
        FillQuad(&ctx, a, b, c, d, 128, 128, 128, 1, 8, 40, 1, mode);
        assert(s_vram[0][0] == bg);
        assert(s_vram[0][1] == 0x001f);
        assert(s_vram[0][2] == Reference(0, bg, mode, 1));
        assert(s_vram[0][3] == Reference(0xd7e8, bg, mode, 1));
        assert(s_vram[0][4] == bg);
    }
    CheckTexturedCoverage();
    CheckOpaqueTexelBoundary();
    CheckAffineInterpolation();
    CheckDialoguePortrait();
    puts("Vita transparency, exact spans and fixed-point affine UV regression: PASS");
    return 0;
}
