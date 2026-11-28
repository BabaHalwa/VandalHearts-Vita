/* Exercise the real ordering-table walker with recorded GPU submissions. */
#define VH_VITA_GPU 1
#include "libgpu.c"
#include <assert.h>

static unsigned char staged[70], seen[70];
static int numStaged, numSeen, attempts, failAt, nativeBlend, resolved, sampled, patches, valid;
static RECT lastPatch;
static int fixtureEffects, emptyDraw;
static int patchPolicy;
static int hardwareReplay, benchmarkFailed;

int HiresActive(void) { return 0; }
int TrcReplaying(void) { return 0; }
int TrcHardwareReplay(void) { return hardwareReplay; }
int TrcPatchPolicy(void) { return patchPolicy; }
int PC_VitaGpuBenchFailed(void) { return benchmarkFailed; }
void PC_VitaGpuBenchBatch(unsigned primitive) { (void)primitive; }
void PC_VitaGpuAccess(const RECT *rect, int write) {
    if (!rect) resolved++;
    if (write) valid = 0;
}
int PC_VitaGpuResolveTexture(const RenderCtx *ctx, const RVert v[4], int page, int clut) {
    (void)ctx; (void)v; (void)page; (void)clut;
    sampled++;
    return 1;
}
int PC_VitaGpuStableSource(int page, int clut) {
    (void)clut;
    return page != 0;
}
int PC_VitaGpuBegin(const RECT *clip) {
    assert(clip->w == 320 && clip->h == 240);
    numStaged = 0;
    return 1;
}
int PC_VitaGpuPatchBegin(const RECT *clip, const RECT *patch) {
    if (!valid) return 0;
    assert(patch->x >= clip->x && patch->y >= clip->y);
    assert(patch->x + patch->w <= clip->x + clip->w && patch->y + patch->h <= clip->y + clip->h);
    lastPatch = *patch;
    patches++;
    return 1;
}
void PC_VitaGpuPatchEnd(const RECT *patch) {
    assert(patch->w == lastPatch.w && patch->h == lastPatch.h);
}
void PC_VitaGpuSoftware(VitaGpuResult reason, unsigned count) { (void)reason; (void)count; }
void PC_VitaGpuSoftwareDraw(unsigned count) { (void)count; }

VitaGpuResult PC_VitaGpuQuad(const RenderCtx *ctx, const RVert v[4],
                            int r, int g, int b, int textured, int page, int clut, int semi, int abr) {
    (void)ctx; (void)v; (void)g; (void)b; (void)page; (void)clut;
    if (textured && !(fixtureEffects && semi)) return VITA_GPU_FEEDBACK;
    if (semi) return VITA_GPU_ABR0 + abr;
    staged[numStaged++] = r;
    return VITA_GPU_OK;
}
VitaGpuResult PC_VitaGpuBlendQuad(const RenderCtx *ctx, const RVert v[4],
                                 int r, int g, int b, int textured, int page, int clut, int abr) {
    (void)ctx; (void)v; (void)g; (void)b; (void)textured; (void)page; (void)clut;
    if (fixtureEffects && emptyDraw && textured) return VITA_GPU_EMPTY;
    if (!nativeBlend) return VITA_GPU_ABR0 + abr;
    staged[numStaged++] = r;
    return VITA_GPU_OK;
}
int PC_VitaGpuSubmit(void) {
    if (++attempts == failAt) {
        benchmarkFailed = hardwareReplay;
        return 0;
    }
    memcpy(seen + numSeen, staged, numStaged);
    numSeen += numStaged;
    return valid = 1;
}
void FillRect(const RenderCtx *rc, int x, int y, int w, int h, int r, int g, int b) {
    (void)rc; (void)x; (void)y; (void)w; (void)h; (void)r; (void)g; (void)b;
    assert(0 && "fixture emits only quads");
}
void FillQuad(const RenderCtx *ctx, RVert a, RVert b, RVert c, RVert d,
              int r, int g, int blue, int textured, int page, int clut, int semi, int abr) {
    (void)ctx; (void)a; (void)b; (void)c; (void)d;
    (void)g; (void)blue; (void)page; (void)clut; (void)semi; (void)abr;
    if (textured && !fixtureEffects) assert(sampled == 1);
    seen[numSeen++] = r;
}

static void CheckFrame(int feedback, int wide) {
    POLY_F4 flat[70] = {0};
    POLY_FT4 texture = {0};
    unsigned int ot[1];
    ClearOTag(ot, 1);
    numSeen = attempts = resolved = sampled = patches = valid = 0;
    for (int i = 69; i >= 0; i--) {
        POLY_F4 *p = &flat[i];
        SetPolyF4(p);
        p->r0 = i;
        if (i == 34 || i == 37) {
            SetSemiTrans(p, 1);
            p->x0 = p->x2 = -2;
            p->x1 = p->x3 = wide ? 240 : 8;
            p->y0 = p->y1 = 10;
            p->y2 = p->y3 = 20;
        }
        if (feedback && i == 35) {
            SetPolyFT4(&texture);
            texture.r0 = i;
            AddPrim(ot, &texture);
        } else {
            AddPrim(ot, p);
        }
    }
    if (hardwareReplay) {
        assert(TryVitaDraw(ot[0]) == VITA_GPU_SUBMIT);
        assert(benchmarkFailed && attempts == 1 && numSeen == 0);
        return;
    }
    assert(TryVitaDraw(ot[0]) == VITA_GPU_OK && numSeen == 70);
    for (int i = 0; i < 70; i++) assert(seen[i] == i);
    assert(resolved == 0 && sampled == feedback);
    if (!nativeBlend && !failAt && !feedback) {
        if (wide) {
            assert(attempts == 3 && patches == 2);
        } else {
            assert(attempts == 2 && patches == 1);
            assert(lastPatch.x == 0 && lastPatch.y == 16 && lastPatch.w == 10 && lastPatch.h == 22);
        }
    }
}


static void CheckEffects(int empty) {
    POLY_F4 flat[6] = {0};
    POLY_FT4 effects[6] = {0};
    unsigned int ot[1];
    const int count = empty ? 3 : 6;
    ClearOTag(ot, 1);
    numSeen = attempts = resolved = sampled = patches = valid = 0;
    fixtureEffects = nativeBlend = 1;
    emptyDraw = empty;
    for (int i = count - 1; i >= 0; i--) {
        if (i == 1 || (!empty && (i == 2 || i == 4))) {
            POLY_FT4 *p = &effects[i];
            SetPolyFT4(p);
            SetSemiTrans(p, 1);
            p->tpage = 8;
            p->r0 = i;
            p->x0 = 32; p->y0 = 12;
            p->x1 = 47; p->y1 = 16;
            p->x2 = 29; p->y2 = 25;
            p->x3 = i == 2 ? 32 : 44; p->y3 = i == 2 ? 12 : 28;
            AddPrim(ot, p);
        } else {
            POLY_F4 *p = &flat[i];
            SetPolyF4(p);
            p->r0 = i;
            p->x0 = p->x2 = 32; p->x1 = p->x3 = 38;
            p->y0 = p->y1 = 15; p->y2 = p->y3 = 23;
            AddPrim(ot, p);
        }
    }
    assert(TryVitaDraw(ot[0]) == VITA_GPU_OK && attempts == 2 && resolved == 0 && sampled == 0);
    if (empty) {
        assert(numSeen == 2 && seen[0] == 0 && seen[1] == 2 && patches == 0);
    } else {
        assert(numSeen == count && patches == 1);
        for (int i = 0; i < count; i++) assert(seen[i] == i);
    }
    fixtureEffects = emptyDraw = 0;
}

static void CheckPatchPolicy(void) {
    for (patchPolicy = 0; patchPolicy <= 2; patchPolicy++) {
        for (int i = 0; i < 3; i++) {
            s_vitaCommands[i] = (VitaDrawCommand){.textured = 1, .semi = 1, .page = 8,
                .verts = {{40,40,0,0},{72,40,0,0},{40,72,0,0},{72,72,0,0}}};
        }
        PlanEffectPatches(3, 3);
        assert(s_vitaCommands[0].patchEnd == (patchPolicy == 1 ? 3 : 0));
    }
    patchPolicy = 0;
}

int main(void) {
    SetDefDrawEnv(&s_drawEnv, 0, 16, 320, 240);
    for (nativeBlend = 0; nativeBlend < 2; nativeBlend++)
        for (failAt = 0; failAt <= 2; failAt++)
            CheckFrame(0, 0);
    nativeBlend = failAt = 0;
    CheckFrame(1, 0);
    CheckFrame(0, 1);
    CheckEffects(0);
    CheckEffects(1);
    CheckPatchPolicy();
    failAt = hardwareReplay = 1;
    CheckFrame(0, 0);
    puts("Vita mixed GPU/CPU order, coalesced patches, framebuffer feedback and submission retries: PASS");
    return 0;
}
