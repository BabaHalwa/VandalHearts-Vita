/* The SDL Vita GXM renderer supplies the shader and display queue. This backend
 * submits PS1 geometry to it in order and tracks CPU/GPU ownership of VRAM. */
#include "pc_vita_log.h"
#ifdef VH_VITA_RELEASE
#include "pc_release_settings.h"
#endif
#include <SDL2/SDL.h>
#ifdef VH_VITAGL
#include "pc_vitagl.h"
#endif
#include <psp2/gxm.h>
#ifdef VH_VITA_60FPS
#include <psp2/display.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#endif
#include <psp2/kernel/modulemgr.h>
#ifdef VH_VITA_HIRES_FAST
#include <psp2/kernel/sysmem.h>
#endif
#include <psp2/shacccg.h>
#include <malloc.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc_vita_gpu.h"
#ifdef VH_VITA_HIRES_FAST
#include "pc_vita_hires.h"
#endif
#if defined(VH_VITA_DIAGNOSTICS) && !defined(VH_VITAGL)
#include "pc_bench_pixels.h"
#endif
#include "pc_profile.h"
#include "pc_spu_async.h"
#include "pc_atlas_index.h"
#ifdef VH_VITA_60FPS
#include "pc_etc_internal.h"
#endif
#ifdef VH_VITA_WIDESCREEN
#include "pc_vita_wide.h"
#include "pc_vita_wide_geometry.h"
#include "pc_vita_wide_pack.h"
#include "pc_overlay.h"
#endif

enum { WIDTH = 320, HEIGHT = 240, ATLAS_SIZE = 1024, MAX_VERTS = 24576 };
typedef struct {
    SDL_Texture *texture;
    const SceGxmTexture *sampler;
    uint32_t *pixels;
    unsigned pitch;
} ColorSurface;
#ifdef VH_VITA_HIRES_FAST
enum { HIRES_SCALE = 2, HIRES_WIDTH = WIDTH * HIRES_SCALE, HIRES_HEIGHT = HEIGHT * HIRES_SCALE,
       HIRES_DAMAGE_RECTS = 16 };
typedef struct {
    ColorSurface buffers[2];
    RECT damage[HIRES_DAMAGE_RECTS];
    unsigned damageCount;
    int front, valid;
} HiResPage;
#endif
typedef struct {
    RECT rect;
    ColorSurface buffers[2];
    int front, valid, dirty;
#ifdef VH_VITA_HIRES_FAST
    HiResPage hires;
#endif
} DrawSurface;
typedef struct {
    SDL_Rect uv, location;
    RECT pixels, palette;
    int page, clut, rgb, valid, hasSTP, blend;
    uint32_t window;
#ifdef VH_VITA_60FPS
    unsigned born;
#endif
} AtlasEntry;

static SceGxmContext *s_context;
static ColorSurface *s_capture;
static unsigned s_captureWidth = WIDTH, s_captureHeight = HEIGHT;
static const SceGxmTexture **s_samplerCapture;
static SDL_Renderer *s_renderer;
static SDL_Texture *s_atlas, *s_seed;
static const SceGxmTexture *s_atlasSampler, *s_seedSampler;
static DrawSurface s_surfaces[2] = {
    { .rect = { 0, 16, WIDTH, HEIGHT } }, { .rect = { 0, 272, WIDTH, HEIGHT } }
};
static DrawSurface *s_draw;
#ifdef VH_VITA_60FPS
int g_pcTargetFps = 30;
int g_pcFpsDiag;

typedef struct {
    PcFpsCamera camera;
    unsigned scope, generation, atlasVersion, category;
    int wide;
} FpsDraw;

enum { FPS_ATLAS_HISTORY = 128, FPS_ATLAS_WRITES = 64, FPS_ATLAS_PIXELS = 16384 };
static struct {
    AtlasEntry entry;
    unsigned retired;
} s_fpsAtlas[FPS_ATLAS_HISTORY];
static struct {
    RECT rect;
    int all;
} s_fpsWrites[FPS_ATLAS_WRITES];
static unsigned s_fpsAtlasHead, s_fpsAtlasCount, s_fpsAtlasVersion;

static struct {
    FpsDraw page[2];
    PcFpsCamera camera;
    ColorSurface target, snapshot;
    const RVert *originalVerts;
    const char *blocked;
    unsigned scope, category, generation, pageDraw[2], seen[2], signature[2], lastSignature;
    unsigned replayVersion, uploadPixels, atlasReused, atlasRefill, features[12];
    int signatureValid;
    int armed, capture, drawPage, nextY, shownPage, shownWide, active;
    int width, height, scale, wing, painted, disabled, timedOut, clipCenter;
    int cooldown, adaptive, suspended, slow, recovery, diag;
    double workDeadline, workCost, presentCost, lastOriginalMs, phase;
    double clockTicksMs;
    Uint64 clockOrigin, frequency, frameStart, nativeUs, prepUs, stageUs, submitUs, queueUs, idleUs, syncUs;
    unsigned limiterMs;
    unsigned workerMiss, phaseMiss, workMiss, submitMiss, adaptiveSkip, nativeFrames, queueCount;
    unsigned lastQueueVcount, queueGap[4], gapBins[4];
    Uint64 reportStart, lastPresent, gapSum, gapMax, workMax;
    unsigned gapCount, originals, generated, presented, duplicates, ticks, eligible;
    unsigned ineligible, unpaired, cameraReject, deadlineReject, overruns, rejects[VITA_GPU_REASON_COUNT];
} s_fps = {.shownPage = -1, .drawPage = -1};
static unsigned s_fpsFlipVblank, s_fpsFlipGaps[4];

static void StartFps(void);
static void FpsKick(int newer);
#endif
#ifdef VH_VITA_WIDESCREEN
int g_vitaWideSetting;
static struct {
    ColorSurface page[2];
    ColorSurface snapshot;
    SDL_Texture *black;
    unsigned scope, valid[2];
    const char *pageReason[2], *pageScene[2], *lastReason, *unavailable;
    int pageFailed[2];
    int pageDense[2];
    const char *overlayReason;
    int overlayActive, overlayFailed, overlayEnabled, unavailableFailed;
    int requested, enabled, staging, submitting, gxmError, pageIndex;
    int packed, scale, wing, width, height;
    int effects, painted;
    unsigned blendScenes;
    uint64_t snapshotBytes;
    unsigned attempts, frames, shown, scenes, vertices, rejects, waits;
    unsigned nativeScenes, hdScenes;
    unsigned centerBlocked, denseCenters, denseShown;
    int drawing;
    unsigned uploadsAtStart, waitsAtStart, lastFailure;
    unsigned atlasBudget, atlasEntries, atlasShelf, atlasUploadError;
    const char *atlasReason;
    unsigned lastReportDraw;
    int lastEffective;
    uint64_t start, workTicks, submitTicks, uploadBytes, clearBytes, sampledBytes;
    PcProfileTime profileStart;
} s_wide = {.scale = 2};
static void StartWide(void);
static int s_panoramaFix = 1;

static void WideAspect(int effective, const char *reason) {
    s_wide.overlayReason = reason;
    s_wide.overlayActive = effective;
    s_wide.overlayFailed = 0;
}

void PC_VitaWideReport(void) {
    const char *reason = s_wide.overlayReason;
    int effective = s_wide.overlayActive;
    if (!s_wide.requested || !reason) return;
    if (s_wide.lastReason && effective == s_wide.lastEffective &&
        (!strcmp(s_wide.lastReason, reason) || s_drawFrame - s_wide.lastReportDraw < 120)) return;
    s_wide.lastReason = reason;
    s_wide.lastEffective = effective;
    s_wide.lastReportDraw = s_drawFrame;
    int scale = PC_VitaGpuActiveScale();
    PC_LOG("[wide] requested=16:9 effective=%s target=%dx%d reason=%s\n",
           effective ? "16:9" : "4:3", effective ? WIDTH * s_wide.scale + 2 * s_wide.wing : WIDTH * scale,
           effective ? s_wide.height : HEIGHT * scale, reason);
}

const char *PC_VitaWideOverlay(void) {
    static char text[65];
#ifdef VH_VITA_RELEASE
    if (!s_wide.requested || !g_vhReleaseWideOsd) return NULL;
#else
    if (!s_wide.requested || !s_wide.overlayEnabled) return NULL;
#endif
    if (s_wide.overlayActive) return "WIDE ACTIVE";
    snprintf(text, sizeof(text), "%s: %.44s", s_wide.overlayFailed ? "WIDE RENDER FAILED" : "WIDE BLOCKED",
             s_wide.overlayReason ? s_wide.overlayReason : "waiting for a field draw");
    return text;
}

void PC_VitaWidePresentBlocked(const char *reason) {
    if (s_wide.requested) WideAspect(0, reason);
}

static void WideFailed(const char *reason) {
    WideAspect(0, reason);
    s_wide.overlayFailed = 1;
}

static void WideUnavailable(const char *reason, int failed) {
    s_wide.unavailable = reason;
    s_wide.unavailableFailed = failed;
    s_wide.enabled = 0;
    s_wide.scope = s_wide.valid[0] = s_wide.valid[1] = 0;
    if (failed) WideFailed(reason);
    else WideAspect(0, reason);
}

static const char *WideGpuReason(VitaGpuResult result) {
    switch (result) {
    case VITA_GPU_DITHER: return "wing packet requires PS1 dithering";
    case VITA_GPU_WRAP: return "wing packet wraps texture coordinates";
    case VITA_GPU_FEEDBACK: return "wing packet reads a native draw page";
    case VITA_GPU_ATLAS: return "wing atlas allocation or upload failed";
    case VITA_GPU_CAPACITY: return "wing geometry buffer full";
    case VITA_GPU_BLEND_UNAVAILABLE: return "wing packet requires destination blending";
    case VITA_GPU_ABR0: case VITA_GPU_ABR1: case VITA_GPU_ABR2: case VITA_GPU_ABR3:
        return "wing packet requires PS1 transparency";
    case VITA_GPU_SUBMIT: return "wide GXM submission failed";
    case VITA_GPU_STATE: return "incompatible draw state";
    default: return "unsupported wing packet";
    }
}
#endif
static AtlasEntry s_entries[PC_ATLAS_ENTRIES + 1];
static PcAtlasIndex s_atlasIndex = {.limit = PC_ATLAS_ENTRIES};
static unsigned s_atlasX = 4, s_atlasY = 4, s_shelfH;
static int s_atlasNeedsReset;
static unsigned s_atlasReadPages;
static struct {
    unsigned peak, lookups, probes, supersetHits, evictions, invalidations, resets, wideRetries;
} s_cache;
static unsigned s_denseEffectPatches, s_benchDenseEffectPatches;
static SDL_Vertex s_vertices[MAX_VERTS];
static SDL_Rect s_blendRects[MAX_VERTS / 6];
static int s_count, s_primitiveCount, s_enabled, s_blendEnabled, s_blending;
#ifdef VH_VITA_FAST_GAMEPLAY
int g_vitaGpuSchedule = 1; /* A=0, C=1, selected at the next DrawOTag. */
static int s_gameFastTargets;
#endif
#ifdef VH_VITA_HIRES_FAST
int g_vitaGxmScale = HIRES_SCALE;
static int s_hiresEnabled;
int PC_VitaGpuActiveScale(void) { return s_hiresEnabled ? HIRES_SCALE : 1; }
static unsigned s_hiresColorBytes;
static unsigned s_hiresBatches, s_hiresBlends, s_hiresSeeds, s_hiresPatches, s_hiresPatchBytes;
static unsigned s_hiresBenchBatches, s_hiresBenchBlends, s_hiresBenchSeeds;
static unsigned s_hiresBenchPatches, s_hiresBenchPatchBytes;
#ifdef VH_MULTICORE_V2
static int s_hiresOpaque, s_hiresCompleteOverwrite;
static unsigned s_hiresOmitted, s_hiresBenchOmitted;
static unsigned s_hiresScenesOmitted, s_hiresBenchScenesOmitted;
#endif
static const void *s_gxmStream0;
static struct {
    const void *stream, *indices;
    const SceGxmTexture *seedSampler;
    unsigned count, nativeDraws, mirrorDraws;
    int capture, replay, error, skipSeed;
} s_hiresDraw;
static void StartHiRes(void);
static void DisableHiRes(const char *reason);
#endif
static uint32_t s_upload[WIDTH * HEIGHT];
static struct {
    unsigned frames, gpuFrames, mixedFrames, gpu, blendGpu, cpu, transitions, frameTransitions, maxTransitions;
    unsigned waits, reads, readPixels, patchPixels, reasons[VITA_GPU_REASON_COUNT];
    int last, usedGpu, usedCpu;
} s_stats;

static SceGxmShaderPatcher *s_patcher;
static SceGxmVertexProgram *s_blendVertex;
static SceGxmFragmentProgram *s_blendFragment;
static const SceGxmVertexProgram *s_currentVertex;
static const SceGxmFragmentProgram *s_currentFragment;
static unsigned s_atlasUnit, s_backgroundUnit;
static int CheckBlendPrograms(void);
static int s_flatPolygons, s_texturedSpans;
static int CheckTexturedSpans(void);
#ifndef VH_VITAGL
static SceGxmFragmentProgram *s_affineFragment;
static unsigned s_affineAtlasUnit;
static int s_affineEnabled;
static int CheckAffineUv(void);
#endif
static unsigned s_affineQuads, s_directQuads, s_uvSpanQuads;
static unsigned s_benchAffineQuads, s_benchDirectQuads, s_benchUvSpanQuads;
int PC_VitaGpuBlendActive(void) { return s_blendEnabled; }
int PC_VitaGpuEnabled(void) { return s_enabled; }
static int s_benchCounting, s_benchInDraw, s_benchPresenting, s_benchFailed;
static unsigned s_benchDraw, s_benchTick, s_benchPrimitive;
static unsigned s_benchBlends, s_benchSeeds, s_benchAtlasUploads, s_benchPatchUploads, s_benchInvalidations;
static uint64_t s_benchSeedBytes, s_benchAtlasBytes, s_benchPatchBytes, s_benchPrepBytes;
static unsigned s_benchPrepUploads, s_benchPrepWaits, s_benchPrepReads;
static unsigned s_benchBegins, s_benchEnds, s_benchDisplayBegins, s_benchTargets;
static unsigned s_benchBatches, s_benchWaits, s_benchUploads, s_benchReads, s_benchReadPixels;
static uint64_t s_benchBytes;
static struct {
    const SceGxmTexture *background;
    unsigned draws, count;
    int result, affine, noSeed;
} s_blendPass;

static void BenchFailure(const char *function, int rc, unsigned primitive,
                         unsigned format, unsigned count) {
    if (s_benchFailed || !s_benchDraw || !TrcHardwareReplay()) return;
    const char *error = SDL_GetError();
    s_benchFailed = 1;
    PC_LOG("[bench-error] call=%s rc=%d/0x%08x SDL=\"%s\" draw=%u tick=%u ps1=0x%02x "
           "gxmType=0x%x indexFormat=0x%x indices=%u target=%s pageY=%d pageValid=%d "
           "shader=%d blend=%d affine=%d pass=%u expectedIndices=%u gxmContext=%d programs=%d/%d "
           "blendPrograms=%d/%d samplers=%d/%d present=%d\n",
           function, rc, (unsigned)rc, error, s_benchDraw, s_benchTick, s_benchPrimitive,
           primitive, format, count, SDL_GetRenderTarget(s_renderer) ? "offscreen" : "display",
           s_draw ? s_draw->rect.y : -1, s_draw && s_draw->valid, s_blendEnabled,
           s_blending, s_blendPass.affine, s_blendPass.draws, s_blendPass.count, s_context != NULL,
           s_currentVertex != NULL, s_currentFragment != NULL, s_blendVertex != NULL,
           s_blendFragment != NULL, s_atlasSampler != NULL, s_blendPass.background != NULL,
           s_benchPresenting);
}

static int BenchCheck(const char *function, int rc) {
    if (rc) BenchFailure(function, rc, 0, 0, 0);
    return rc;
}

static SDL_LogOutputFunction s_previousSdlLog;
static void *s_previousSdlLogData;
static SDL_LogPriority s_previousRenderLogPriority;
static void SDLCALL BenchSdlLog(void *userdata, int category, SDL_LogPriority priority, const char *message) {
    (void)userdata;
    if (category == SDL_LOG_CATEGORY_RENDER && strstr(message, "POOL OVERFLOW"))
        BenchCheck("SDL Vita vertex pool allocation (NULL / POOL OVERFLOW)", -1);
    if (s_previousSdlLog) s_previousSdlLog(s_previousSdlLogData, category, priority, message);
}
void PC_VitaGpuBenchCaptureSdlLog(int active) {
    if (active) {
        SDL_LogGetOutputFunction(&s_previousSdlLog, &s_previousSdlLogData);
        s_previousRenderLogPriority = SDL_LogGetPriority(SDL_LOG_CATEGORY_RENDER);
        SDL_LogSetPriority(SDL_LOG_CATEGORY_RENDER, SDL_LOG_PRIORITY_ERROR);
        SDL_LogSetOutputFunction(BenchSdlLog, NULL);
    } else {
        SDL_LogSetOutputFunction(s_previousSdlLog, s_previousSdlLogData);
        SDL_LogSetPriority(SDL_LOG_CATEGORY_RENDER, s_previousRenderLogPriority);
    }
}

/* SDL 2's public read-pixels call rejects GXM render targets. Capture only
 * the SDK surface created by our SDL_CreateTexture call, using public GXM
 * function signatures. The SDK provides the mapped address and true pitch. */
#ifndef VH_VITAGL
#ifdef VH_VITA_60FPS
int __real_sceDisplaySetFrameBuf(const SceDisplayFrameBuf *, SceDisplaySetBufSync);
int __wrap_sceDisplaySetFrameBuf(const SceDisplayFrameBuf *frame, SceDisplaySetBufSync sync) {
    int result = __real_sceDisplaySetFrameBuf(frame, sync);
    /* SDL's display callback runs separately from the game thread. */
    if (!result && frame && __atomic_load_n(&g_pcFpsDiag, __ATOMIC_RELAXED)) {
        unsigned vblank = 1 + sceDisplayGetVcount() + (sync == SCE_DISPLAY_SETBUF_NEXTFRAME);
        unsigned previous = __atomic_exchange_n(&s_fpsFlipVblank, vblank, __ATOMIC_RELAXED);
        if (previous) {
            unsigned gap = vblank - previous;
            __atomic_fetch_add(&s_fpsFlipGaps[gap < 3 ? gap : 3], 1, __ATOMIC_RELAXED);
        }
    }
    return result;
}

int __real_sceGxmDisplayQueueAddEntry(SceGxmSyncObject *, SceGxmSyncObject *, const void *);
int __wrap_sceGxmDisplayQueueAddEntry(SceGxmSyncObject *old, SceGxmSyncObject *next, const void *data) {
    if (!s_fps.diag) return __real_sceGxmDisplayQueueAddEntry(old, next, data);
    Uint64 start = sceKernelGetProcessTimeWide();
    int rc = __real_sceGxmDisplayQueueAddEntry(old, next, data);
    s_fps.queueUs += sceKernelGetProcessTimeWide() - start;
    if (!rc) {
        unsigned vcount = sceDisplayGetVcount();
        if (s_fps.lastQueueVcount) {
            unsigned gap = vcount - s_fps.lastQueueVcount;
            s_fps.queueGap[gap < 3 ? gap : 3]++;
        }
        s_fps.lastQueueVcount = vcount;
        s_fps.queueCount++;
    }
    return rc;
}
#endif

int __real_sceGxmCreateContext(const SceGxmContextParams *, SceGxmContext **);
int __wrap_sceGxmCreateContext(const SceGxmContextParams *params, SceGxmContext **context) {
    int rc = __real_sceGxmCreateContext(params, context);
    if (rc == 0) s_context = *context;
    return rc;
}

int __real_sceGxmColorSurfaceInit(SceGxmColorSurface *, SceGxmColorFormat,
    SceGxmColorSurfaceType, SceGxmColorSurfaceScaleMode, SceGxmOutputRegisterSize,
    unsigned, unsigned, unsigned, void *);
int __wrap_sceGxmColorSurfaceInit(SceGxmColorSurface *surface, SceGxmColorFormat format,
    SceGxmColorSurfaceType type, SceGxmColorSurfaceScaleMode scale, SceGxmOutputRegisterSize reg,
    unsigned w, unsigned h, unsigned stride, void *data) {
    int rc = __real_sceGxmColorSurfaceInit(surface, format, type, scale, reg, w, h, stride, data);
    if (rc == 0 && s_capture && w == s_captureWidth && h == s_captureHeight && stride >= w &&
        type == SCE_GXM_COLOR_SURFACE_LINEAR && format == SCE_GXM_COLOR_FORMAT_A8B8G8R8) {
        s_capture->pixels = data;
        s_capture->pitch = stride;
    }
    return rc;
}

int __real_sceGxmTextureInitLinear(SceGxmTexture *, const void *, SceGxmTextureFormat, unsigned, unsigned, unsigned);
int __wrap_sceGxmTextureInitLinear(SceGxmTexture *texture, const void *data, SceGxmTextureFormat format,
                                 unsigned w, unsigned h, unsigned mipCount) {
    int rc = __real_sceGxmTextureInitLinear(texture, data, format, w, h, mipCount);
    if (rc == 0 && s_samplerCapture) *s_samplerCapture = texture;
    return rc;
}

int __real_sceGxmShaderPatcherCreate(const SceGxmShaderPatcherParams *, SceGxmShaderPatcher **);
int __wrap_sceGxmShaderPatcherCreate(const SceGxmShaderPatcherParams *p, SceGxmShaderPatcher **patcher) {
    int rc = __real_sceGxmShaderPatcherCreate(p, patcher);
    if (rc == 0) s_patcher = *patcher;
    return rc;
}

void __real_sceGxmSetVertexProgram(SceGxmContext *, const SceGxmVertexProgram *);
void __wrap_sceGxmSetVertexProgram(SceGxmContext *ctx, const SceGxmVertexProgram *p) {
    if (ctx == s_context) s_currentVertex = p;
    __real_sceGxmSetVertexProgram(ctx, p);
}

void __real_sceGxmSetFragmentProgram(SceGxmContext *, const SceGxmFragmentProgram *);
void __wrap_sceGxmSetFragmentProgram(SceGxmContext *ctx, const SceGxmFragmentProgram *p) {
    if (ctx == s_context) s_currentFragment = p;
    __real_sceGxmSetFragmentProgram(ctx, p);
}

int __real_sceGxmBeginScene(SceGxmContext *, unsigned, const SceGxmRenderTarget *,
    const SceGxmValidRegion *, SceGxmSyncObject *, SceGxmSyncObject *,
    const SceGxmColorSurface *, const SceGxmDepthStencilSurface *);
int __wrap_sceGxmBeginScene(SceGxmContext *ctx, unsigned flags, const SceGxmRenderTarget *target,
    const SceGxmValidRegion *region, SceGxmSyncObject *vertexSync, SceGxmSyncObject *fragmentSync,
    const SceGxmColorSurface *color, const SceGxmDepthStencilSurface *depth) {
    if (s_benchInDraw && !s_benchPresenting && ctx == s_context) {
        s_benchBegins++;
        s_benchDisplayBegins += fragmentSync != NULL;
    }
    int rc = __real_sceGxmBeginScene(ctx, flags, target, region, vertexSync, fragmentSync, color, depth);
#ifdef VH_VITA_WIDESCREEN
    if (ctx == s_context && s_wide.submitting) {
        if (rc) s_wide.gxmError = rc;
        else s_wide.scenes++;
    } else if (ctx == s_context && !rc && s_wide.drawing) {
        if (s_hiresDraw.replay) s_wide.hdScenes++;
        else s_wide.nativeScenes++;
    }
#endif
#ifdef VH_VITA_HIRES_FAST
    if (rc && s_hiresDraw.replay && ctx == s_context) s_hiresDraw.error = rc;
#endif
    return BenchCheck("sceGxmBeginScene", rc);
}
int __real_sceGxmEndScene(SceGxmContext *, const SceGxmNotification *, const SceGxmNotification *);
int __wrap_sceGxmEndScene(SceGxmContext *ctx, const SceGxmNotification *vertex,
                          const SceGxmNotification *fragment) {
    if (s_benchInDraw && !s_benchPresenting && ctx == s_context) s_benchEnds++;
    int rc = __real_sceGxmEndScene(ctx, vertex, fragment);
#ifdef VH_VITA_WIDESCREEN
    if (rc && ctx == s_context && s_wide.submitting) s_wide.gxmError = rc;
#endif
#ifdef VH_VITA_HIRES_FAST
    if (rc && s_hiresDraw.replay && ctx == s_context) s_hiresDraw.error = rc;
#endif
    return BenchCheck("sceGxmEndScene", rc);
}

int __real_sceGxmDraw(SceGxmContext *, SceGxmPrimitiveType, SceGxmIndexFormat, const void *, unsigned);
#ifdef VH_VITA_HIRES_FAST
int __real_sceGxmSetVertexStream(SceGxmContext *, unsigned, const void *);
int __wrap_sceGxmSetVertexStream(SceGxmContext *ctx, unsigned slot, const void *stream) {
    int rc = __real_sceGxmSetVertexStream(ctx, slot, stream);
    if (!rc && ctx == s_context && slot == 0) s_gxmStream0 = stream;
    return rc;
}

/* Reuse SDL's native geometry stream before presentation rotates its arena.
 * The 2x viewport scales the existing vertex shader's normalized positions. */
static int DrawHiResGeometry(SceGxmContext *ctx, SceGxmPrimitiveType primitive,
                             SceGxmIndexFormat format, const void *indices, unsigned count) {
    if (s_hiresDraw.error) return s_hiresDraw.error;
    if (++s_hiresDraw.mirrorDraws != 1 || count != 6 || primitive != SCE_GXM_PRIMITIVE_TRIANGLES ||
        format != SCE_GXM_INDEX_FORMAT_U16 || !s_currentVertex || !s_currentFragment || !s_gxmStream0)
        return s_hiresDraw.error = -1;
    int rc = s_hiresDraw.skipSeed ? 0 : __real_sceGxmDraw(ctx, primitive, format, indices, count);
    if (rc) return s_hiresDraw.error = rc;
    __real_sceGxmSetVertexProgram(ctx, s_blendVertex);
    __real_sceGxmSetFragmentProgram(ctx, s_blending ? s_blendFragment : s_affineFragment);
    rc = __real_sceGxmSetVertexStream(ctx, 0, s_hiresDraw.stream);
    if (!rc)
        rc = sceGxmSetFragmentTexture(ctx, s_blending ? s_atlasUnit : s_affineAtlasUnit, s_atlasSampler);
    if (!rc && s_blending)
        rc = sceGxmSetFragmentTexture(ctx, s_backgroundUnit, s_hiresDraw.seedSampler);
    if (!rc)
        rc = __real_sceGxmDraw(ctx, primitive, format, s_hiresDraw.indices, s_hiresDraw.count);
    __real_sceGxmSetVertexProgram(ctx, s_currentVertex);
    __real_sceGxmSetFragmentProgram(ctx, s_currentFragment);
    int restore = __real_sceGxmSetVertexStream(ctx, 0, s_gxmStream0);
    int textureRestore = sceGxmSetFragmentTexture(ctx, 0, s_hiresDraw.seedSampler);
    if (rc) return s_hiresDraw.error = rc;
    return s_hiresDraw.error = restore ? restore : textureRestore;
}
#endif
int __wrap_sceGxmDraw(SceGxmContext *ctx, SceGxmPrimitiveType primitive, SceGxmIndexFormat format,
                    const void *indices, unsigned count) {
#ifdef VH_VITA_HIRES_FAST
    if (ctx == s_context) {
        if (s_hiresDraw.replay) return DrawHiResGeometry(ctx, primitive, format, indices, count);
        if (s_hiresDraw.capture && ++s_hiresDraw.nativeDraws == 2 &&
            primitive == SCE_GXM_PRIMITIVE_TRIANGLES && format == SCE_GXM_INDEX_FORMAT_U16 &&
            count == (unsigned)s_count) {
            s_hiresDraw.stream = s_gxmStream0;
            s_hiresDraw.indices = indices;
            s_hiresDraw.count = count;
        }
    }
#endif
    const char *call = "sceGxmDraw";
    int rc;
    if ((!s_blendPass.background && !s_blendPass.affine) || ctx != s_context) {
        rc = __real_sceGxmDraw(ctx, primitive, format, indices, count);
        if (rc) BenchFailure(call, rc, primitive, format, count);
        return rc;
    }
    /* SDL flushes the seed copy then blend geometry in the same scene. */
    if (primitive != SCE_GXM_PRIMITIVE_TRIANGLES || format != SCE_GXM_INDEX_FORMAT_U16 ||
        !s_currentVertex || !s_currentFragment) {
        call = "blend draw contract (type/format/program)";
        rc = -1;
    } else if (++s_blendPass.draws == 1 && !s_blendPass.noSeed) {
        call = "sceGxmDraw(seed)";
        rc = count == 6 ? __real_sceGxmDraw(ctx, primitive, format, indices, count) : -1;
        if (count != 6) call = "blend draw contract (seed index count)";
    } else if (s_blendPass.draws != (s_blendPass.noSeed ? 1u : 2u) ||
               count != s_blendPass.count || s_blendPass.result) {
        call = "blend draw contract (geometry index count/order)";
        rc = -1;
    } else {
        __real_sceGxmSetVertexProgram(ctx, s_blendVertex);
        int affine = s_blendPass.affine;
        __real_sceGxmSetFragmentProgram(ctx, affine ? s_affineFragment : s_blendFragment);
        call = "sceGxmSetFragmentTexture(atlas)";
        rc = sceGxmSetFragmentTexture(ctx, affine ? s_affineAtlasUnit : s_atlasUnit, s_atlasSampler);
        if (!rc && !affine) {
            call = "sceGxmSetFragmentTexture(background)";
            rc = sceGxmSetFragmentTexture(ctx, s_backgroundUnit, s_blendPass.background);
        }
        if (!rc) {
            call = affine ? "sceGxmDraw(affine UV)" : "sceGxmDraw(blend)";
            rc = __real_sceGxmDraw(ctx, primitive, format, indices, count);
        }
        __real_sceGxmSetVertexProgram(ctx, s_currentVertex);
        __real_sceGxmSetFragmentProgram(ctx, s_currentFragment);
        int restore = sceGxmSetFragmentTexture(ctx, 0, s_atlasSampler);
        if (restore && !rc) BenchFailure("sceGxmSetFragmentTexture(restore)", restore, primitive, format, count);
    }
    if (rc) BenchFailure(call, rc, primitive, format, count);
    return s_blendPass.result = rc;
}

/* Keep these programs independent of SDL's embedded GXP binaries. Only the
 * public texture-geometry stream layout from SDL 2.32.8 is shared. */
static const char s_vertexSource[] =
    "void main(float2 pos, float2 uv, float4 rgba,"
    " out float4 position : POSITION, out float2 tex : TEXCOORD0,"
    " out float2 screen : TEXCOORD1, out float4 shade : COLOR0) {"
    " screen = pos / float2(320.0, 240.0);"
    " position = float4(2.0 * screen.x - 1.0, 1.0 - 2.0 * screen.y, 0.0, 1.0);"
    " tex = uv; shade = rgba; }";
#endif
static const char s_fragmentSource[] =
    "float4 main(float2 tex : TEXCOORD0, float2 screen : TEXCOORD1, float4 shade : COLOR0,"
    " uniform sampler2D atlas, uniform sampler2D background) : COLOR {"
    " float mode = floor(shade.a * 255.0 + 0.5);"
    " bool useDither = mode >= 8.0; if (useDither) mode -= 8.0;"
    " bool useFlatColor = mode >= 4.0; if (useFlatColor) mode -= 4.0;"
    " float4 src = tex2D(atlas, tex);"
    " float4 dst = tex2D(background, screen);"
    " if (!useFlatColor && src.a < 0.25) return dst;"
    " if (!useFlatColor && src.a > 0.75) return float4(src.rgb, 1.0);"
    " float3 fg = floor((useFlatColor ? shade.rgb : src.rgb) * 31.875 + 0.001);"
    " if (useDither) { float2 pixel=floor(screen*float2(320.0,240.0));"
    " float2 xy=pixel-4.0*floor(pixel*0.25);"
    " float4 ditherValues=xy.y<1.0?float4(-4,0,-3,1):xy.y<2.0?float4(2,-2,3,-1):"
    " xy.y<3.0?float4(-3,1,-4,0):float4(3,-1,2,-2);"
    " float delta=xy.x<1.0?ditherValues.x:xy.x<2.0?ditherValues.y:xy.x<3.0?ditherValues.z:ditherValues.w;"
    " fg=floor(clamp(floor(shade.rgb*255.0+0.5)+delta,0.0,255.0)*0.125); }"
    " float3 bg = floor(dst.rgb * 31.875 + 0.001);"
    " float3 c;"
    " if (mode < 0.5) c = floor((bg + fg) * 0.5);"
    " else if (mode < 1.5) c = min(bg + fg, 31.0);"
    " else if (mode < 2.5) c = max(bg - fg, 0.0);"
    " else c = min(bg + floor(fg * 0.25), 31.0);"
    " return float4((c * 8.0 + floor(c * 0.25)) / 255.0, useFlatColor ? 1.0 : 0.0); }";

#ifndef VH_VITAGL
/* The 12.12 UV plane is interpolated relative to its tile, below 256
 * texels. Recover that lattice BEFORE flooring to select a texel; placing
 * the resulting lookup at its center avoids the sampler's boundary tie.
 * Projected triangles encode their atlas tile in RGBA (high bytes <= 3).
 * Existing unit/flat/span vertices carry A=255 and keep their direct UV. */
static const char s_affineSource[] =
    "float4 main(float2 tex : TEXCOORD0, float4 shade : COLOR0,"
    " uniform sampler2D atlas) : COLOR {"
    " float4 color;"
    " if (shade.a < 0.5) {"
    "   float4 tile = floor(shade * 255.0 + 0.5);"
    "   float2 offset = tile.rb + 256.0 * tile.ga;"
    "   float2 fixedUv = floor(tex * 4194304.0 + 0.5);"
    "   float2 index = floor(fixedUv / 4096.0);"
    "   color = tex2D(atlas, (offset + index + 0.5) / 1024.0);"
    " } else { color = tex2D(atlas, tex) * shade; }"
    " clip(color.a - 0.5);"
    " return float4(color.rgb, 1.0); }";
#endif

#ifndef VH_VITAGL
static SceShaccCgSourceFile s_shaderFile;
static SceShaccCgSourceFile *OpenShader(const char *name, const SceShaccCgSourceLocation *from,
                                    const SceShaccCgCompileOptions *opt, const char **error) {
    (void)from;
    (void)opt;
    if (!strcmp(name, s_shaderFile.fileName)) return &s_shaderFile;
    if (error) *error = "Unexpected shader include";
    return NULL;
}

static void *ShaderAlloc(unsigned size) { return malloc(size); }

static SceGxmProgram *CompileShader(const char *source, SceShaccCgTargetProfile profile) {
    const char *stage = profile == SCE_SHACCCG_PROFILE_VP ? "vertex" : "fragment";
    SceShaccCgCompileOptions options;
    SceShaccCgCallbackList callbacks;
    SceGxmProgram *program = NULL;
    sceShaccCgInitializeCompileOptions(&options);
    sceShaccCgInitializeCallbackList(&callbacks, SCE_SHACCCG_TRIVIAL);
    s_shaderFile = (SceShaccCgSourceFile){"vh_blend.cg", source, strlen(source)};
    callbacks.openFile = OpenShader;
    options.mainSourceFile = s_shaderFile.fileName;
    options.targetProfile = profile;
    const SceShaccCgCompileOutput *output = sceShaccCgCompileProgram(&options, &callbacks, 0);
    if (!output) { PC_LOG("[gxm] %s compiler returned no result\n", stage); return NULL; }
    if (output->programData && output->programSize) {
        program = memalign(16, output->programSize);
        if (program) memcpy(program, output->programData, output->programSize);
    }
    for (int i = 0; i < output->diagnosticCount; i++)
        PC_LOG("[gxm] blend %s shader: %s\n", stage, output->diagnostics[i].message);
    sceShaccCgDestroyCompileOutput(output);
    if (program && sceGxmProgramCheck(program)) {
        free(program);
        program = NULL;
    }
    PC_LOG("[gxm] blend %s program %s\n", stage, program ? "compiled and validated" : "unavailable");
    return program;
}

static void CreateAffineProgram(const SceGxmProgram *vp, SceGxmProgram *fp) {
    if (!fp) return;
    const SceGxmProgramParameter *atlas = sceGxmProgramFindParameterByName(fp, "atlas");
    SceGxmShaderPatcherId id = NULL;
    if (atlas && !sceGxmShaderPatcherRegisterProgram(s_patcher, fp, &id)) {
        if (!sceGxmShaderPatcherCreateFragmentProgram(s_patcher, id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
                                                      SCE_GXM_MULTISAMPLE_NONE, NULL, vp, &s_affineFragment)) {
            s_affineAtlasUnit = sceGxmProgramParameterGetResourceIndex(atlas);
            return;
        }
        sceGxmShaderPatcherUnregisterProgram(s_patcher, id);
    }
    free(fp);
}

static int CreateBlendPrograms(void) {
    const char *setting = getenv("VH_VITA_GPU_BLEND");
    if (!s_patcher || (setting && !strcmp(setting, "0"))) return 0;
    SceUID compiler = sceKernelLoadStartModule("ur0:data/libshacccg.suprx", 0, NULL, 0, NULL, NULL);
    if (compiler < 0) {
        PC_LOG("[gxm] ShaccCg load failed: 0x%08x\n", (unsigned)compiler);
        return 0;
    }
    sceShaccCgSetDefaultAllocator(ShaderAlloc, free);
    SceGxmProgram *vp = CompileShader(s_vertexSource, SCE_SHACCCG_PROFILE_VP);
    SceGxmProgram *fp = CompileShader(s_fragmentSource, SCE_SHACCCG_PROFILE_FP);
    SceGxmProgram *affine = CompileShader(s_affineSource, SCE_SHACCCG_PROFILE_FP);
    sceShaccCgReleaseCompiler();
    sceKernelStopUnloadModule(compiler, 0, NULL, 0, NULL, NULL);
    SceGxmShaderPatcherId vpId = NULL, fpId = NULL;
    const SceGxmProgramParameter *p, *bg;
    SceGxmVertexAttribute attributes[] = {
        {0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0},
        {0, 8, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0},
        {0, 16, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 0}
    };
    const SceGxmVertexStream stream = {20, SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
    static const char *const names[] = {"pos", "uv", "rgba"};
    if (!vp || !fp) goto fail;
    for (unsigned i = 0; i < sizeof(names) / sizeof(*names); i++) {
        p = sceGxmProgramFindParameterByName(vp, names[i]);
        if (!p) goto fail;
        attributes[i].regIndex = sceGxmProgramParameterGetResourceIndex(p);
    }
    p = sceGxmProgramFindParameterByName(fp, "atlas");
    bg = sceGxmProgramFindParameterByName(fp, "background");
    if (!p || !bg) { PC_LOG("[gxm] atlas or background sampler missing\n"); goto fail; }
    s_atlasUnit = sceGxmProgramParameterGetResourceIndex(p);
    s_backgroundUnit = sceGxmProgramParameterGetResourceIndex(bg);
    if (s_atlasUnit == s_backgroundUnit ||
        sceGxmShaderPatcherRegisterProgram(s_patcher, vp, &vpId) ||
        sceGxmShaderPatcherRegisterProgram(s_patcher, fp, &fpId) ||
        sceGxmShaderPatcherCreateVertexProgram(s_patcher, vpId, attributes, 3, &stream, 1, &s_blendVertex) ||
        sceGxmShaderPatcherCreateFragmentProgram(s_patcher, fpId, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
                                                SCE_GXM_MULTISAMPLE_NONE, NULL, vp, &s_blendFragment))
        goto fail;
    PC_LOG("[gxm] blend bindings atlas=%u background=%u stride=%u\n",
           (unsigned)s_atlasUnit, (unsigned)s_backgroundUnit, (unsigned)sizeof(SDL_Vertex));
    CreateAffineProgram(vp, affine);
    /* The patcher references the program buffers for the life of the renderer. */
    return 1;
fail:
    if (s_blendVertex) sceGxmShaderPatcherReleaseVertexProgram(s_patcher, s_blendVertex);
    s_blendVertex = NULL;
    if (fpId) sceGxmShaderPatcherUnregisterProgram(s_patcher, fpId);
    if (vpId) sceGxmShaderPatcherUnregisterProgram(s_patcher, vpId);
    free(affine);
    free(fp);
    free(vp);
    return 0;
}

#endif
static struct {
    unsigned batches, shaders, waits, uploadBytes, readPixels, invalidations;
    unsigned uploads, readbacks, gpuToCpu, cpuToGpu, atlasHits, atlasResets;
    unsigned spanPrimitives, spanRuns, spanRejected, affineQuads, directQuads, uvSpanQuads;
    unsigned seedUploads, seedBytes, atlasUploads, atlasBytes, patchUploads, patchBytes;
} tick;

void PC_VitaGpuTickBegin(void) { memset(&tick,0,sizeof(tick)); }
void PC_VitaGpuTickReport(void) {
    PC_LOG(" uploads=%u readbacks=%u gpuToCpu=%u cpuToGpu=%u",
           tick.uploads, tick.readbacks, tick.gpuToCpu, tick.cpuToGpu);
    PC_LOG(" spans=%u/%u/%u", tick.spanPrimitives, tick.spanRuns, tick.spanRejected);
    PC_LOG(" atlasHits=%u atlasResets=%u", tick.atlasHits, tick.atlasResets);
    PC_LOG(" batches=%u blendPass=%u waits=%u uploadedBytes=%u readPixels=%u invalidated=%u",
            tick.batches,tick.shaders,tick.waits,tick.uploadBytes,tick.readPixels,tick.invalidations);
}

static unsigned Expand(unsigned c) { return (c << 3) | (c >> 2); }
static uint32_t PackABGR(unsigned r, unsigned g, unsigned b, unsigned a) {
    return Expand(r) | (Expand(g) << 8) | (Expand(b) << 16) | (a << 24);
}
static unsigned short UnpackABGR(uint32_t c) {
    return ((c >> 3) & 31) | ((c >> 6) & 0x3e0) | ((c >> 9) & 0x7c00) |
           ((c >> 24) == 0 ? 0x8000 : 0);
}
static int Overlaps(const RECT *a, const RECT *b) {
    return a && b && a->w > 0 && a->h > 0 && b->w > 0 && b->h > 0 &&
           a->x < b->x + b->w && b->x < a->x + a->w &&
           a->y < b->y + b->h && b->y < a->y + a->h;
}
static DrawSurface *FindSurface(const RECT *r) {
    for (unsigned i = 0; i < sizeof(s_surfaces) / sizeof(*s_surfaces); i++) {
        DrawSurface *s = &s_surfaces[i];
        if (s->rect.x == r->x && s->rect.y == r->y && s->rect.w == r->w && s->rect.h == r->h)
            return s;
    }
    return NULL;
}
static int s_gpuIdle;
static void FinishGpu(void) {
    if (s_gpuIdle) return;
    PcProfileTime timer = PC_PROFILE_START();
#ifdef VH_VITAGL
    VglWait();
#else
    BenchCheck("SDL_RenderFlush(wait)", SDL_RenderFlush(s_renderer));
    PcProfileTime finish = PC_PROFILE_START();
#ifdef VH_VITA_60FPS
    Uint64 fpsStart = s_fps.diag ? sceKernelGetProcessTimeWide() : 0;
#endif
    sceGxmFinish(s_context);
#ifdef VH_VITA_60FPS
    if (fpsStart) s_fps.syncUs += sceKernelGetProcessTimeWide() - fpsStart;
#endif
    PC_PROFILE_END(PCP_GXM_FINISH, finish);
#endif
    s_gpuIdle = 1;
    PC_PROFILE_END(PCP_GXM_SYNC, timer);
    s_stats.waits++; tick.waits++;
}

#ifdef VH_VITA_60FPS
static void FpsRetireTexture(const AtlasEntry *entry) {
    if (g_pcTargetFps != 60) return;
    unsigned i = s_fpsAtlasHead++ % FPS_ATLAS_HISTORY;
    s_fpsAtlas[i].entry = *entry;
    s_fpsAtlas[i].retired = s_fpsAtlasVersion;
    if (s_fpsAtlasCount < FPS_ATLAS_HISTORY) s_fpsAtlasCount++;
}

static int FpsDrawPageSource(const RECT *words, const RECT *palette) {
    for (unsigned i = 0; i < 2; ++i)
        if (Overlaps(&s_surfaces[i].rect, words) ||
            (palette->w && Overlaps(&s_surfaces[i].rect, palette))) return 1;
    return 0;
}

static int FpsTextureChanged(const RECT *words, const RECT *palette) {
    unsigned count = s_fpsAtlasVersion - s_fps.replayVersion;
    if (count > FPS_ATLAS_WRITES) return 1;
    for (unsigned i = 0; i < count; ++i) {
        unsigned index = (s_fpsAtlasVersion - i) % FPS_ATLAS_WRITES;
        if (s_fpsWrites[index].all || Overlaps(&s_fpsWrites[index].rect, words) ||
            (palette->w && Overlaps(&s_fpsWrites[index].rect, palette))) return 1;
    }
    return 0;
}
#endif

static void InvalidateAtlas(const RECT *rect) {
    if (rect && s_atlasReadPages != 3) {
        for (unsigned page = 0; page < 2; page++)
            if (!(s_atlasReadPages & (1u << page)) &&
                !memcmp(rect, &s_surfaces[page].rect, sizeof(*rect))) return;
    }
#ifdef VH_VITA_60FPS
    if (g_pcTargetFps == 60) {
        unsigned i = ++s_fpsAtlasVersion % FPS_ATLAS_WRITES;
        s_fpsWrites[i].all = !rect;
        if (rect) s_fpsWrites[i].rect = *rect;
    }
#endif
    for (unsigned i = 1; i <= s_atlasIndex.used; i++) {
        AtlasEntry *entry = &s_entries[i];
        if (!entry->valid || (rect && !Overlaps(rect, &entry->pixels) && !Overlaps(rect, &entry->palette)))
            continue;
#ifdef VH_VITA_60FPS
        FpsRetireTexture(entry);
#endif
        PC_AtlasRemove(&s_atlasIndex, i);
        entry->valid = 0;
        tick.invalidations++;
        s_cache.invalidations++;
    }
}

static void ClearAtlasMetadata(void) {
    PC_AtlasClearIndex(&s_atlasIndex);
    s_atlasReadPages = 0;
#ifdef VH_VITA_60FPS
    s_fpsAtlasCount = 0;
#endif
}

static void RetireAtlasShelf(void) {
    /* The atlas stores texture bytes until every native, HD and wing reader
     * has finished. Only this path permits writing into old rectangles. */
    FinishGpu();
    ClearAtlasMetadata();
    s_atlasX = s_atlasY = 4;
    s_shelfH = 0;
    s_atlasNeedsReset = 0;
    s_cache.resets++;
    tick.atlasResets++;
}

static void DecodeSurfaceRows(const uint32_t *pixels, unsigned pitch,
                              unsigned short (*vram)[PC_GPU_VRAM_W], const RECT *rect) {
    for (int y = 0; y < rect->h; y++) {
        unsigned short *dst = &vram[rect->y + y][rect->x];
        int x = 0;
#if defined(__ARM_NEON)
        for (; x + 4 <= rect->w; x += 4) {
            uint32x4_t rgba = vld1q_u32(pixels + x);
            uint32x4_t r = vandq_u32(vshrq_n_u32(rgba, 3), vdupq_n_u32(31));
            uint32x4_t g = vandq_u32(vshrq_n_u32(rgba, 6), vdupq_n_u32(0x3e0));
            uint32x4_t b = vandq_u32(vshrq_n_u32(rgba, 9), vdupq_n_u32(0x7c00));
            uint32x4_t mask = vceqq_u32(vshrq_n_u32(rgba, 24), vdupq_n_u32(0));
            uint32x4_t rgb = vorrq_u32(vorrq_u32(r, g), b);
            vst1_u16(dst + x, vmovn_u32(vorrq_u32(rgb, vandq_u32(mask, vdupq_n_u32(0x8000)))));
        }
#endif
        for (; x < rect->w; x++) dst[x] = UnpackABGR(pixels[x]);
        pixels += pitch;
    }
}

static void ReadSurface(const DrawSurface *s, const RECT *rect) {
    unsigned short (*vram)[PC_GPU_VRAM_W] = PC_GpuVramRaw();
    const ColorSurface *front = &s->buffers[s->front];
    const uint32_t *pixels = front->pixels + (rect->y - s->rect.y) * front->pitch + rect->x - s->rect.x;
    PcProfileTime timer = PC_PROFILE_START();
    DecodeSurfaceRows(pixels, front->pitch, vram, rect);
    PC_PROFILE_END(PCP_GXM_READBACK, timer);
    s_stats.reads++; tick.readbacks++;
    s_stats.readPixels += rect->w * rect->h; tick.readPixels += rect->w * rect->h;
}

#ifdef VH_VITA_HIRES_FAST
/* CPU writes leave final native words in the shadow VRAM. Update the
 * associated 2x cells before their next use, without sampling a 2x image
 * back into PS1 VRAM or replacing the rest of the high-resolution page. */
static void RefreshHiRes(DrawSurface *s);

static void DamageHiRes(DrawSurface *s, const RECT *rect) {
    HiResPage *page = &s->hires;
    RECT clipped;
    if (!page->valid || !PC_VitaHiResClipDamage(&s->rect, rect, &clipped)) return;
    if (clipped.w == WIDTH && clipped.h == HEIGHT) {
        page->valid = 0;
        page->damageCount = 0;
        return;
    }
    if (page->damageCount == HIRES_DAMAGE_RECTS) RefreshHiRes(s);
    page->damage[page->damageCount++] = clipped;
}

static void RefreshHiRes(DrawSurface *s) {
    HiResPage *page = &s->hires;
    if (!s_hiresEnabled || !page->valid || !page->damageCount) return;
    FinishGpu();
    PcProfileTime timer = PC_PROFILE_START();
    unsigned short (*vram)[PC_GPU_VRAM_W] = PC_GpuVramRaw();
    const ColorSurface *front = &page->buffers[page->front];
    for (unsigned i = 0; i < page->damageCount; ++i) {
        const RECT *rect = &page->damage[i];
        for (int y = 0; y < rect->h; ++y) {
            const unsigned short *src = &vram[rect->y + y][rect->x];
            uint32_t *dst = front->pixels + 2 * ((rect->y + y - s->rect.y) * front->pitch
                                                + rect->x - s->rect.x);
            for (int x = 0; x < rect->w; ++x) {
                unsigned color = src[x];
                uint32_t rgba = PackABGR(color & 31, (color >> 5) & 31, (color >> 10) & 31,
                                         color & 0x8000 ? 0 : 255);
                PC_VitaHiResWriteCell(dst + 2 * x, front->pitch, rgba);
            }
        }
        unsigned bytes = 4 * HIRES_SCALE * HIRES_SCALE * rect->w * rect->h;
        s_hiresPatchBytes += bytes;
        if (s_benchInDraw) s_hiresBenchPatchBytes += bytes;
    }
    s_hiresPatches += page->damageCount;
    if (s_benchInDraw) s_hiresBenchPatches += page->damageCount;
    page->damageCount = 0;
    __sync_synchronize();
    PC_PROFILE_END(PCP_GXM_HIRES_PATCH, timer);
}
#endif

#if defined(VH_VITA_DIAGNOSTICS) && !defined(VH_VITAGL)
static BenchPixelPage BenchPage(const DrawSurface *s) {
    return (BenchPixelPage){s->rect.x, s->rect.y, s->rect.w, s->rect.h,
                            s->buffers[s->front].pitch, s->front, s->valid, s->dirty};
}

void PC_VitaGpuBenchCapturePixels(BenchPixelSnapshot *pixels) {
    /* The benchmark has already submitted all PS1 commands and returned to
     * the display target. Wait without an SDL flush or changing ownership. */
    sceGxmFinish(s_context);
    memcpy(pixels->shadow, PC_GpuVramRaw(), sizeof(pixels->shadow));
    memcpy(pixels->native, pixels->shadow, sizeof(pixels->native));
    for (unsigned i = 0; i < BENCH_PIXEL_PAGES; ++i) {
        const DrawSurface *s = &s_surfaces[i];
        const ColorSurface *front = &s->buffers[s->front];
        pixels->page[i] = BenchPage(s);
        if (!s->valid) {
            memset(pixels->abgr[i], 0, sizeof(pixels->abgr[i]));
            continue;
        }
        for (unsigned y = 0; y < BENCH_PAGE_H; ++y)
            memcpy(pixels->abgr[i][y], front->pixels + y * front->pitch, sizeof(pixels->abgr[i][y]));
        if (s->dirty)
            DecodeSurfaceRows(&pixels->abgr[i][0][0], BENCH_PAGE_W, pixels->native, &s->rect);
    }
}

unsigned PC_VitaGpuBenchComparePixels(const BenchPixelSnapshot *before) {
    sceGxmFinish(s_context);
    unsigned changed = memcmp(before->shadow, PC_GpuVramRaw(), sizeof(before->shadow)) != 0;
    for (unsigned i = 0; i < BENCH_PIXEL_PAGES; ++i) {
        const DrawSurface *s = &s_surfaces[i];
        const ColorSurface *front = &s->buffers[s->front];
        BenchPixelPage page = BenchPage(s);
        if (memcmp(&before->page[i], &page, sizeof(page))) changed |= 2;
        if (!s->valid) continue;
        for (unsigned y = 0; y < BENCH_PAGE_H; ++y) {
            if (memcmp(before->abgr[i][y], front->pixels + y * front->pitch, sizeof(before->abgr[i][y]))) {
                changed |= 4u << i;
                break;
            }
        }
    }
    return changed;
}
#endif

void PC_VitaGpuAccess(const RECT *rect, int write) {
    int finished = 0;
    if (!s_enabled) return;
    for (unsigned i = 0; i < sizeof(s_surfaces) / sizeof(*s_surfaces); i++) {
        DrawSurface *s = &s_surfaces[i];
        if (rect && !Overlaps(rect, &s->rect)) continue;
#ifdef VH_VITA_WIDESCREEN
        if (write) {
#ifdef VH_VITA_60FPS
            s_fps.page[i].generation = s_fps.pageDraw[i] = 0;
#endif
            s_wide.valid[i] = 0;
            s_wide.pageReason[i] = "native display page changed";
        }
#endif
        if (write == 2 && rect && rect->x <= s->rect.x && rect->y <= s->rect.y &&
            rect->x + rect->w >= s->rect.x + WIDTH && rect->y + rect->h >= s->rect.y + HEIGHT)
            s->dirty = 0; /* CPU is replacing every pixel. The GPU allocation stays alive. */
        if (s->dirty) {
            if (!finished) {
                FinishGpu();
                finished = 1;
            }
            if (!write && rect) {
                int x = SDL_max(rect->x, s->rect.x), y = SDL_max(rect->y, s->rect.y);
                int w = SDL_min(rect->x + rect->w, s->rect.x + WIDTH) - x;
                int h = SDL_min(rect->y + rect->h, s->rect.y + HEIGHT) - y;
                ReadSurface(s, &(RECT){x, y, w, h});
                if (w != WIDTH || h != HEIGHT) continue;
            } else ReadSurface(s, &s->rect);
            s->dirty = 0;
        }
        if (write) {
            s->valid = 0;
#ifdef VH_VITA_HIRES_FAST
            if (s_hiresEnabled) DamageHiRes(s, rect);
#endif
        }
    }
    if (write) InvalidateAtlas(rect);
}

/* A conservative 256x256 UV footprint also covers texture windows and
 * wrapped UVs. Wrapped VRAM addresses take the ordinary resolve path. */
int PC_VitaGpuStableSource(int page, int clut) {
    int depth = (page >> 7) & 3;
    RECT words = {(page & 15) * 64, ((page >> 4) & 1) * 256,
                  depth == 0 ? 64 : depth == 1 ? 128 : 256, 256};
    RECT palette = {(clut & 63) * 16, (clut >> 6) & 511,
                    depth == 0 ? 16 : depth == 1 ? 256 : 0, 1};
    if (words.x + words.w > PC_GPU_VRAM_W || palette.x + palette.w > PC_GPU_VRAM_W) return 0;
    for (unsigned i = 0; i < sizeof(s_surfaces) / sizeof(*s_surfaces); i++)
        if (Overlaps(&s_surfaces[i].rect, &words) || Overlaps(&s_surfaces[i].rect, &palette)) return 0;
    return 1;
}

int PC_VitaGpuPatchBegin(const RECT *clip, const RECT *patch) {
    DrawSurface *surface = FindSurface(clip);
    if (!s_enabled || !surface) return 0;
#ifdef VH_VITA_HIRES_FAST
    if (!surface->valid && s_hiresEnabled && surface->hires.valid) {
        s_draw = surface;
        return 1; /* native VRAM is already current, preserve the separate 2x page */
    }
#endif
    if (!surface->valid) return 0;
    s_draw = surface;
    /* The mapped render targets are uncached CDRAM in SDL's GXM backend.
     * Finish before reading or editing the current front surface. */
    FinishGpu();
    if (s_draw->dirty) {
        ReadSurface(s_draw, patch);
        if (patch->w == WIDTH && patch->h == HEIGHT) s_draw->dirty = 0;
    }
    return 1;
}

void PC_VitaGpuPatchEnd(const RECT *patch) {
#ifdef VH_VITA_HIRES_FAST
    if (s_hiresEnabled) DamageHiRes(s_draw, patch);
    if (!s_draw->valid) {
        InvalidateAtlas(patch);
        return;
    }
#endif
    unsigned short (*vram)[PC_GPU_VRAM_W] = PC_GpuVramRaw();
    const ColorSurface *front = &s_draw->buffers[s_draw->front];
    uint32_t *pixels = front->pixels + (patch->y - s_draw->rect.y) * front->pitch + patch->x - s_draw->rect.x;
    PcProfileTime timer = PC_PROFILE_START();
    for (int y = 0; y < patch->h; y++) {
        for (int x = 0; x < patch->w; x++) {
            unsigned c = vram[patch->y + y][patch->x + x];
            pixels[x] = PackABGR(c & 31, (c >> 5) & 31, (c >> 10) & 31, c & 0x8000 ? 0 : 255);
        }
        pixels += front->pitch;
    }
    __sync_synchronize();
    PC_PROFILE_END(PCP_GXM_PATCH, timer);
    PC_PROFILE_END(PCP_GXM_UPLOAD, timer);
    unsigned bytes = 4 * patch->w * patch->h;
    s_stats.patchPixels += patch->w * patch->h;
    tick.uploads++; tick.uploadBytes += bytes;
    tick.patchUploads++; tick.patchBytes += bytes;
    InvalidateAtlas(patch);
}

#ifdef VH_VITA_WIDESCREEN
static int MakeDrawTarget(ColorSurface *surface, unsigned width, unsigned height);

void PC_VitaGpuDensePatchBounds(const RECT *clip, RECT *patch) {
    const DrawSurface *surface = FindSurface(clip);
    /* A missing mirror must be seeded from a complete native page. Resolve
     * the entire page before the software draw if the GPU owns any pixels. */
    if (surface && s_hiresEnabled && !surface->hires.valid) *patch = surface->rect;
}

void PC_VitaGpuDensePatchCenter(const RECT *clip) {
    DrawSurface *surface = FindSurface(clip);
    if (!surface) return;
    s_wide.pageDense[surface - s_surfaces] = 1;
    if (s_wide.enabled && s_wide.scale == 1 && !surface->valid) {
        ColorSurface *front = &surface->buffers[surface->front];
        if (!front->texture && !MakeDrawTarget(front, WIDTH, HEIGHT)) return;
        FinishGpu();
        s_draw = surface;
        surface->dirty = 0;
        surface->valid = 1;
        PC_VitaGpuPatchEnd(&surface->rect);
    }
    HiResPage *page = &surface->hires;
    if (!s_hiresEnabled) return;
    /* CPU drawing has finished in OT order. Expand from current native
     * words on this page. Do it before queuing wings to reuse the preceding
     * patch synchronization instead of waiting for the new wing work. */
    if (!page->valid) {
        page->damage[0] = surface->rect;
        page->damageCount = 1;
        page->valid = 1;
        s_wide.denseCenters++;
    }
    RefreshHiRes(surface);
}
#endif

void PC_VitaGpuInit(SDL_Renderer *renderer) {
#ifdef VH_VITA_60FPS
    const char *fps = getenv("VH_TARGET_FPS");
    g_pcTargetFps = fps && !strcmp(fps, "60") ? 60 : 30;
    const char *mode = getenv("VH_FPS_MODE"), *diagnostics = getenv("VH_FPS_DIAG");
    s_fps.adaptive = mode && (!strcmp(mode, "adaptive") || !strcmp(mode, "performance"));
    s_fps.diag = diagnostics && !strcmp(diagnostics, "1");
    __atomic_store_n(&g_pcFpsDiag, s_fps.diag, __ATOMIC_RELAXED);
    s_fps.frequency = SDL_GetPerformanceFrequency();
    if (s_fps.diag)
        PC_LOG("[fps-config] preset=%s fps=%d adaptive=%d\n", mode ? mode : "manual", g_pcTargetFps, s_fps.adaptive);
#endif
    const char *entryLimit = getenv("VH_ATLAS_ENTRY_LIMIT");
    if (entryLimit) {
        long value = strtol(entryLimit, NULL, 10);
        if (value > 0 && value <= PC_ATLAS_ENTRIES) s_atlasIndex.limit = value;
    }
    PC_LOG("[atlas-cache] limit=%u max=%u metadataBytes=%u\n", s_atlasIndex.limit, PC_ATLAS_ENTRIES,
           (unsigned)(sizeof(s_entries) + sizeof(s_atlasIndex)));
#ifdef VH_VITA_WIDESCREEN
    const char *aspect = getenv("VH_ASPECT");
    const char *panorama = getenv("VH_PANORAMA_FIX");
    s_panoramaFix = !panorama || strcmp(panorama, "0");
    const char *wideOsd = getenv("VH_WIDE_OSD");
    s_wide.requested = g_vitaWideSetting = aspect && !strcmp(aspect, "16:9");
    s_wide.overlayEnabled = !(wideOsd && !strcmp(wideOsd, "0"));
    PC_LOG("[wide] requested=%s policy=%s overlay=%d panoramaPhaseFix=%d\n",
           s_wide.requested ? "16:9" : "4:3", PC_WidePolicyName(), s_wide.overlayEnabled, s_panoramaFix);
#endif
    SDL_RendererInfo info;
    const char *setting = getenv("VH_VITA_GPU");
    const char *accurate = getenv("VH_ACCURATE");
#ifdef VH_VITA_HIRES_FAST
    const char *scale = getenv("VH_GXM_SCALE");
    g_vitaGxmScale = scale && !strcmp(scale, "1") ? 1 : HIRES_SCALE;
    PC_LOG("[gxm-hires] requested=%dx%d (restart setting), native VRAM=1024x512\n",
           WIDTH * g_vitaGxmScale, HEIGHT * g_vitaGxmScale);
#endif
#ifndef VH_VITAGL
    if (!s_context) {
        PC_LOG("[renderer] software primitives: SDL GXM context unavailable\n");
#ifdef VH_VITA_HIRES_FAST
        DisableHiRes("GXM context unavailable");
#endif
#ifdef VH_VITA_WIDESCREEN
        WideUnavailable("GXM context unavailable", 0);
#endif
        return;
    }
#endif
    if ((setting && !strcmp(setting, "0")) ||
        (getenv("VH_GPU_RECORD") && !TrcRecordingGxm()) || getenv("VH_VRAM_DUMP") || getenv("VH_GPU_PRIM_LOG") ||
        getenv("VH_TILELOG") || getenv("VH_CAM_OSD") || (accurate && accurate[0] == '0')) {
        PC_LOG("[renderer] software primitives: configuration or capture mode\n");
#ifdef VH_VITA_HIRES_FAST
        DisableHiRes("software renderer selected");
#endif
#ifdef VH_VITA_WIDESCREEN
        WideUnavailable("software renderer selected", 0);
#endif
        return;
    }
#ifndef VH_VITAGL
    if (SDL_GetRendererInfo(renderer, &info) || !info.name || strcmp(info.name, "VITA gxm") ||
        !(info.flags & SDL_RENDERER_TARGETTEXTURE)) {
        PC_LOG("[renderer] software primitives: incompatible SDL renderer\n");
#ifdef VH_VITA_HIRES_FAST
        DisableHiRes("incompatible SDL renderer");
#endif
#ifdef VH_VITA_WIDESCREEN
        WideUnavailable("incompatible SDL renderer", 0);
#endif
        return;
    }
#endif
    s_renderer = renderer;
    s_enabled = 1;
#ifndef VH_VITAGL
    s_blendEnabled = CreateBlendPrograms();
#else
    if (!VglCheckSurface()) {
        PC_LOG("[vitaGL] framebuffer mapping check failed, using software primitives\n");
        s_enabled=0;
        return;
    }
    s_blendEnabled = VglBuildBlend(s_fragmentSource);
#endif
    PC_LOG("[renderer] PS1 blend shader setup %s\n", s_blendEnabled ? "passed" : "unavailable");
    if (s_blendEnabled) {
        s_blendEnabled = CheckBlendPrograms();
        PC_LOG("[renderer] PS1 blend pixel self-test %s\n", s_blendEnabled ? "passed" : "failed");
    }
    if (s_blendEnabled) {
        s_texturedSpans = 1;
        s_texturedSpans = CheckTexturedSpans();
        s_blendEnabled = 1; /* the independent rectangle test already passed */
        PC_LOG("[renderer] exact textured span pixel test %s\n", s_texturedSpans ? "passed" : "failed");
    }
    if (s_blendEnabled) {
        s_flatPolygons = 1;
        s_flatPolygons = CheckBlendPrograms();
        PC_LOG("[gpu] flat translucent polygon pixel check %s\n",s_flatPolygons?"passed":"failed");
    }
#ifdef VH_VITAGL
    PC_LOG("[renderer] vitaGL PS1 hardware primitives enabled\n");
#else
    if (s_affineFragment) {
        s_affineEnabled = 1;
        s_affineEnabled = CheckAffineUv();
    }
    PC_LOG("[renderer] fixed-point affine UV pixel self-test %s\n",
           s_affineEnabled ? "passed" : s_affineFragment ? "failed" : "unavailable");
    PC_LOG("[renderer] direct GXM PS1 hardware primitives enabled\n");
#endif
    PC_LOG( "[gxm] 5-bit blend shader %s\n", s_blendEnabled ? "available" : "unavailable");
#ifdef VH_VITA_FAST_GAMEPLAY
    const char *schedule = getenv("VH_GXM_SCHEDULE");
    g_vitaGpuSchedule = !(schedule && (!strcmp(schedule, "A") || !strcmp(schedule, "0")));
    PC_LOG("[gxm-schedule] startup=%c\n", g_vitaGpuSchedule ? 'C' : 'A');
#endif
#ifdef VH_VITA_HIRES_FAST
    StartHiRes();
#endif
#ifdef VH_VITA_WIDESCREEN
    StartWide();
#endif
#ifdef VH_VITA_60FPS
    StartFps();
#endif
}

static SDL_Texture *MakeTexture(int access, int w, int h, SDL_BlendMode blend, const SceGxmTexture **sampler) {
    *sampler = NULL;
    s_samplerCapture = sampler;
    SDL_Texture *t = SDL_CreateTexture(s_renderer, SDL_PIXELFORMAT_ABGR8888, access, w, h);
    if (!t) BenchCheck(access == SDL_TEXTUREACCESS_TARGET ? "SDL_CreateTexture(draw page)" :
                       w == WIDTH ? "SDL_CreateTexture(seed)" : "SDL_CreateTexture(atlas)", -1);
    s_samplerCapture = NULL;
#ifdef VH_VITAGL
    if (t && s_capture) {
        s_capture->pixels = VglPixels(t);
        s_capture->pitch = WIDTH;
    }
#endif
    if (t) {
        BenchCheck("SDL_SetTextureScaleMode", SDL_SetTextureScaleMode(t, SDL_ScaleModeNearest));
        BenchCheck("SDL_SetTextureBlendMode", SDL_SetTextureBlendMode(t, blend));
    }
    return t;
}

static int MakeDrawTarget(ColorSurface *surface, unsigned width, unsigned height) {
    s_capture = surface;
    s_captureWidth = width;
    s_captureHeight = height;
    surface->texture = MakeTexture(SDL_TEXTUREACCESS_TARGET, width, height, SDL_BLENDMODE_NONE, &surface->sampler);
    s_capture = NULL;
    if (surface->texture && surface->pixels) return 1;
    if (surface->texture) {
        BenchCheck("sceGxmColorSurfaceInit(mapping)", -1);
        SDL_DestroyTexture(surface->texture);
    }
    memset(surface, 0, sizeof(*surface));
    return 0;
}

int PC_VitaGpuBegin(const RECT *clip) {
    if (!s_enabled) return 0;
    s_draw = FindSurface(clip);
    s_count = s_primitiveCount = 0;
    s_blending = 0;
    s_affineQuads = s_directQuads = s_uvSpanQuads = 0;
#ifdef VH_MULTICORE_V2
    s_hiresCompleteOverwrite = 0;
#endif
    if (!s_draw) return 0;
    if (!s_atlas) {
        const uint32_t white = UINT32_MAX;
        const SDL_Rect pixel = {0, 0, 1, 1};
        s_atlas = MakeTexture(SDL_TEXTUREACCESS_STREAMING, ATLAS_SIZE, ATLAS_SIZE, SDL_BLENDMODE_BLEND, &s_atlasSampler);
        if (!s_atlas || BenchCheck("SDL_UpdateTexture(atlas white)", SDL_UpdateTexture(s_atlas, &pixel, &white, sizeof(white)))) {
            if (s_atlas) SDL_DestroyTexture(s_atlas);
            s_atlas = NULL;
            s_enabled = 0;
            return 0;
        }
    }
    /* Reuse the atlas across frames. At capacity, retire it before reusing
     * its address range. Reservations made during a batch never overwrite it. */
    if (s_atlasNeedsReset) RetireAtlasShelf();
    return 1;
}

static unsigned Lit5(unsigned value, int shade) {
    unsigned lit = (value * (unsigned)shade) >> 7;
    return lit > 31 ? 31 : lit;
}

static void SampleRange(int start, int count, int mask, int offset, int *low, int *high) {
    if (!mask) {
        *low = start;
        *high = start + count - 1;
        return;
    }
    *low = 255;
    *high = 0;
    for (int i = start; i < start + count; i++) {
        int coord = (i & ~mask) | offset;
        if (coord < *low) *low = coord;
        if (coord > *high) *high = coord;
    }
}

static AtlasEntry *FindTexture(const SDL_Rect *uv, const RenderCtx *ctx,
                               int page, int clut, int r, int g, int b, int blend, int allowSuperset,
                               VitaGpuResult *failure) {
    unsigned short (*vram)[PC_GPU_VRAM_W] = PC_GpuVramRaw();
    int depth = (page >> 7) & 3;
    int shift = depth > 1 ? 0 : 2 - depth;
    int baseX = (page & 15) * 64, baseY = ((page >> 4) & 1) * 256;
    int rgb = r | (g << 8) | (b << 16);
    int maskU = ctx->twMaskX * 8, maskV = ctx->twMaskY * 8;
    int zeroU = (ctx->twOffX * 8) & maskU, zeroV = (ctx->twOffY * 8) & maskV;
    uint32_t window = ((uint32_t)maskU << 24) | (maskV << 16) | (zeroU << 8) | zeroV;
    int u0, u1, v0, v1;
    RECT words;
    RECT palette = { (clut & 63) * 16, (clut >> 6) & 511, depth == 0 ? 16 : depth == 1 ? 256 : 0, 1 };
    PcProfileTime timer;
    page &= 0x19f; /* strip the semi-transparency mode from the texture key */
    unsigned bucket = PC_AtlasBucket(page, clut, rgb, window, blend);
    unsigned best = 0;
    PcProfileTime lookup = PC_PROFILE_DETAIL() && !(s_cache.lookups & 63u) ? PC_PROFILE_START() : 0;
    s_cache.lookups++;
    for (unsigned i = s_atlasIndex.head[bucket]; i; i = s_atlasIndex.link[i].next) {
        AtlasEntry *entry = &s_entries[i];
        s_cache.probes++;
        if (entry->page != page || entry->clut != clut || entry->rgb != rgb ||
            entry->window != window || entry->blend != blend) continue;
        int exact = SDL_RectEquals(uv, &entry->uv);
        if (!exact && (!allowSuperset || best ||
            !PC_AtlasContains(entry->uv.x, entry->uv.y, entry->uv.w, entry->uv.h,
                             uv->x, uv->y, uv->w, uv->h))) continue;
#ifdef VH_VITA_60FPS
        if (s_fps.active &&
            (entry->born > s_fps.replayVersion ||
             FpsDrawPageSource(&entry->pixels, &entry->palette))) continue;
#endif
        if (Overlaps(&s_draw->rect, &entry->pixels) || Overlaps(&s_draw->rect, &entry->palette)) {
            if (!exact) continue;
            PC_PROFILE_END(PCP_GXM_ATLAS_LOOKUP, lookup);
            *failure = VITA_GPU_FEEDBACK;
            return NULL;
        }
        best = i;
        if (exact) break;
    }
    PC_PROFILE_END(PCP_GXM_ATLAS_LOOKUP, lookup);
#ifdef VH_VITA_60FPS
    if (s_fps.active) {
        if (best) return &s_entries[best];
        /* Metadata removal leaves the old texels intact until shelf reset. */
        for (unsigned i = 0; i < s_fpsAtlasCount; ++i) {
            unsigned j = (s_fpsAtlasHead - 1 - i) % FPS_ATLAS_HISTORY;
            AtlasEntry *entry = &s_fpsAtlas[j].entry;
            if (entry->born > s_fps.replayVersion || s_fpsAtlas[j].retired <= s_fps.replayVersion ||
                entry->page != page || entry->clut != clut || entry->rgb != rgb ||
                entry->window != window || entry->blend != blend) continue;
            if (!SDL_RectEquals(uv, &entry->uv) &&
                (!allowSuperset || !PC_AtlasContains(entry->uv.x, entry->uv.y, entry->uv.w, entry->uv.h,
                                                    uv->x, uv->y, uv->w, uv->h))) continue;
            if (FpsDrawPageSource(&entry->pixels, &entry->palette)) continue;
            s_fps.atlasReused++;
            return entry;
        }
    }
#endif
    if (best) {
        s_atlasIndex.link[best].recent = 1;
        tick.atlasHits++;
        s_cache.supersetHits += !SDL_RectEquals(uv, &s_entries[best].uv);
        return &s_entries[best];
    }
    SampleRange(uv->x, uv->w, maskU, zeroU, &u0, &u1);
    SampleRange(uv->y, uv->h, maskV, zeroV, &v0, &v1);
    words = (RECT){baseX + (u0 >> shift), baseY + v0, (u1 >> shift) - (u0 >> shift) + 1, v1 - v0 + 1};
    if (words.x + words.w > PC_GPU_VRAM_W || palette.x + palette.w > PC_GPU_VRAM_W) {
        *failure = VITA_GPU_WRAP;
        return NULL;
    }
    if (Overlaps(&s_draw->rect, &words) || Overlaps(&s_draw->rect, &palette)) {
        *failure = VITA_GPU_FEEDBACK;
        return NULL;
    }
    *failure = VITA_GPU_ATLAS;
#ifdef VH_VITA_60FPS
    /* Recover an unchanged source into unused shelf space. Keep normal
     * atlas headroom, and never resolve either authoritative draw page. */
    if (s_fps.active && (FpsDrawPageSource(&words, &palette) || FpsTextureChanged(&words, &palette) ||
        s_fps.uploadPixels + uv->w * uv->h > FPS_ATLAS_PIXELS ||
        s_atlasNeedsReset || s_atlasIndex.live + 16 >= s_atlasIndex.limit || PC_FpsOutOfTime()))
        return NULL;
#endif
#ifdef VH_VITA_WIDESCREEN
    if (s_wide.staging
#ifdef VH_VITA_60FPS
        && !s_fps.active
#endif
        && tick.atlasBytes - s_wide.uploadsAtStart +
        4u * uv->w * uv->h > 256u * 1024u) {
        s_wide.atlasBudget++;
        s_wide.atlasReason = "wing atlas upload budget exhausted";
        return NULL;
    }
#endif
    unsigned atlasX = s_atlasX, atlasY = s_atlasY, shelfH = s_shelfH;
    if (!PC_AtlasPlace(ATLAS_SIZE - 4, uv->w, uv->h, &atlasX, &atlasY, &shelfH)) {
#ifdef VH_VITA_60FPS
        if (s_fps.active) return NULL;
#endif
#ifdef VH_VITA_WIDESCREEN
        if (s_wide.staging) {
            s_wide.atlasShelf++;
            s_wide.atlasReason = "wing atlas texture storage exhausted";
        }
#endif
        s_atlasNeedsReset = 1;
        return NULL;
    }

#ifdef VH_VITA_60FPS
    if (s_fps.active) {
        if (atlasY + uv->h > ATLAS_SIZE - 64) return NULL;
        s_fps.uploadPixels += uv->w * uv->h;
    } else
#endif
    {
        PC_VitaGpuAccess(&words, 0);
        if (palette.w) PC_VitaGpuAccess(&palette, 0);
    }
    AtlasEntry staged = { .uv = *uv, .location = {atlasX, atlasY, uv->w, uv->h},
                           .pixels = words, .palette = palette, .page = page, .clut = clut,
                           .rgb = rgb, .window = window, .blend = blend, .valid = 1 };
    timer = PC_PROFILE_START();
    for (int y = 0; y < uv->h; y++) {
        for (int x = 0; x < uv->w; x++) {
            int u = ((uv->x + x) & ~maskU) | zeroU;
            int v = ((uv->y + y) & ~maskV) | zeroV;
            unsigned c = vram[baseY + v][baseX + (u >> shift)];
            if (depth == 0) c = vram[palette.y][palette.x + ((c >> (4 * (u & 3))) & 15)];
            if (depth == 1) c = vram[palette.y][palette.x + ((c >> (8 * (u & 1))) & 255)];
            staged.hasSTP |= (c & 0x8000) != 0;
            unsigned alpha = c ? (blend && (c & 0x8000) ? 128 : 255) : 0;
            s_upload[y * uv->w + x] = PackABGR(Lit5(c & 31, r), Lit5((c >> 5) & 31, g),
                                               Lit5((c >> 10) & 31, b), alpha);
        }
    }
    if (BenchCheck("SDL_UpdateTexture(atlas entry)",
                   SDL_UpdateTexture(s_atlas, &staged.location, s_upload, uv->w * sizeof(*s_upload)))) {
#ifdef VH_VITA_WIDESCREEN
        if (s_wide.staging) {
            s_wide.atlasUploadError++;
            s_wide.atlasReason = "wing atlas SDL upload failed";
        }
#endif
        PC_PROFILE_END(PCP_GXM_ATLAS, timer);
        PC_PROFILE_END(PCP_GXM_UPLOAD, timer);
        return NULL;
    }
    PC_PROFILE_END(PCP_GXM_ATLAS, timer);
    PC_PROFILE_END(PCP_GXM_UPLOAD, timer);
    s_atlasX = atlasX + uv->w;
    s_atlasY = atlasY;
    s_shelfH = SDL_max((unsigned)uv->h, shelfH);
    unsigned bytes = 4 * uv->w * uv->h;
    tick.uploads++; tick.uploadBytes += bytes;
    tick.atlasUploads++; tick.atlasBytes += bytes;
    int evicted;
    unsigned slot = PC_AtlasInsert(&s_atlasIndex, bucket, &evicted);
#ifdef VH_VITA_60FPS
    staged.born = s_fps.active ? s_fps.replayVersion : s_fpsAtlasVersion;
    if (s_fps.active) s_fps.atlasRefill++;
#endif
    s_entries[slot] = staged;
    s_cache.evictions += evicted;
    s_cache.peak = SDL_max(s_cache.peak, s_atlasIndex.live);
    for (unsigned i = 0; i < 2; i++)
        if (Overlaps(&s_surfaces[i].rect, &words) || Overlaps(&s_surfaces[i].rect, &palette))
            s_atlasReadPages |= 1u << i;
    return &s_entries[slot];
}

static AtlasEntry *QuadTexture(const RenderCtx *ctx, const RVert v[4],
                               int page, int clut, int r, int g, int b, int blend, int allowSuperset,
                               VitaGpuResult *failure) {
    int u0 = v[0].u, u1 = u0, v0 = v[0].v, v1 = v0;
    for (int i = 1; i < 4; i++) {
        if (v[i].u < u0) u0 = v[i].u;
        if (v[i].u > u1) u1 = v[i].u;
        if (v[i].v < v0) v0 = v[i].v;
        if (v[i].v > v1) v1 = v[i].v;
    }
    if (u0 < 0 || v0 < 0 || u1 > 255 || v1 > 255) {
        *failure = VITA_GPU_WRAP;
        return NULL;
    }
    return FindTexture(&(SDL_Rect){u0, v0, u1 - u0 + 1, v1 - v0 + 1}, ctx,
                       page, clut, r, g, b, blend, allowSuperset, failure);
}


typedef struct {
    short x, y, width, u, v, du, dv;
} TexturedRun;

typedef struct {
    int count, limit, rejected, second, maxStep;
    int left, top, right, bottom, uMin, vMin, uMax, vMax;
    short firstLeft[HEIGHT], firstRight[HEIGHT];
} TexturedSpans;

static TexturedRun s_spanRuns[MAX_VERTS / 6];

static void CollectTexturedRun(void *arg, int x, int y, int width,
                               u32 u, u32 v, u32 du, u32 dv) {
    TexturedSpans *spans = arg;
    int row = y - s_draw->rect.y;
    if (spans->rejected) return;
    if (row < 0 || row >= HEIGHT ||
        (spans->second && spans->firstRight[row] > spans->firstLeft[row] && x < spans->firstRight[row] && x + width > spans->firstLeft[row])) {
        spans->rejected = 1;
        return;
    }
    if (!spans->second) {
        spans->firstLeft[row] = x;
        spans->firstRight[row] = x + width;
    }
    spans->left = SDL_min(spans->left, x);
    spans->right = SDL_max(spans->right, x + width);
    spans->top = SDL_min(spans->top, y);
    spans->bottom = SDL_max(spans->bottom, y + 1);
    /* Each merged run samples an exact integer progression. Emitting texel
     * centers leaves ample precision for GXM interpolation. Fractional steps
     * and 8-bit wraps split where that progression changes. */
    while (width > 0) {
        if (spans->count == spans->limit) { spans->rejected = 1; return; }
        int startU = u >> 24, startV = v >> 24;
        int stepU = width > 1 ? (int)((u + du) >> 24) - startU : 0;
        int stepV = width > 1 ? (int)((v + dv) >> 24) - startV : 0;
        if (abs(stepU) > spans->maxStep || abs(stepV) > spans->maxStep) stepU = stepV = 0;
        int endU = startU, endV = startV, n = 1;
        u += du;
        v += dv;
        while (n < width &&
               (int)(u >> 24) == endU + stepU && (int)(v >> 24) == endV + stepV) {
            endU += stepU;
            endV += stepV;
            u += du;
            v += dv;
            n++;
        }
        spans->uMin = SDL_min(spans->uMin, SDL_min(startU, endU));
        spans->vMin = SDL_min(spans->vMin, SDL_min(startV, endV));
        spans->uMax = SDL_max(spans->uMax, SDL_max(startU, endU));
        spans->vMax = SDL_max(spans->vMax, SDL_max(startV, endV));
        s_spanRuns[spans->count++] = (TexturedRun){x, y, n, startU, startV, stepU, stepV};
        x += n;
        width -= n;
    }
}

static void QueueTexturedRun(const TexturedRun *run, const AtlasEntry *entry, SDL_Color color) {
    static const unsigned char corners[] = {0, 1, 2, 1, 2, 3};
    float u = entry->location.x + run->u - entry->uv.x + 0.5f - run->du * 0.5f;
    float v = entry->location.y + run->v - entry->uv.y + 0.5f - run->dv * 0.5f;
    for (unsigned i = 0; i < sizeof(corners); i++) {
        int x = corners[i] & 1 ? run->width : 0;
        int y = corners[i] >> 1;
        s_vertices[s_count++] = (SDL_Vertex){
            {run->x - s_draw->rect.x + x, run->y - s_draw->rect.y + y}, color,
            {(u + x * run->du) / ATLAS_SIZE, (v + x * run->dv) / ATLAS_SIZE}
        };
    }
}

static VitaGpuResult QueueTexturedSpansWithStep(const RenderCtx *ctx, const RVert v[4],
                                        int page, int clut, int r, int g, int b, int semi, int abr,
                                        int maxStep) {
    TexturedSpans spans = {.limit = (MAX_VERTS - s_count) / 6,
                           .maxStep = maxStep,
                           .left = PC_GPU_VRAM_W, .top = PC_GPU_VRAM_H,
                           .uMin = 255, .vMin = 255};
    PC_RasterTriangleSpans(ctx, v[0], v[1], v[2], CollectTexturedRun, &spans);
    spans.second = 1;
    PC_RasterTriangleSpans(ctx, v[1], v[2], v[3], CollectTexturedRun, &spans);
    if (spans.rejected) {
        tick.spanRejected++;
        return spans.count == spans.limit ? VITA_GPU_CAPACITY : VITA_GPU_BLEND_FOLDED;
    }
    if (!spans.count) return VITA_GPU_EMPTY;
    SDL_Rect bounds = {spans.left, spans.top, spans.right - spans.left, spans.bottom - spans.top};
    if (semi) {
        for (int i = 0; i < s_primitiveCount; i++)
            if (SDL_HasIntersection(&bounds, &s_blendRects[i])) return VITA_GPU_BLEND_OVERLAP;
    }
    SDL_Rect uv = {spans.uMin, spans.vMin, spans.uMax - spans.uMin + 1, spans.vMax - spans.vMin + 1};
    VitaGpuResult failure;
    const AtlasEntry *entry = FindTexture(&uv, ctx, page, clut, r, g, b, semi, !semi, &failure);
    if (!entry) return failure;
    SDL_Color color = semi ? (SDL_Color){255, 255, 255, abr} : (SDL_Color){255, 255, 255, 255};
    for (int i = 0; i < spans.count; i++) QueueTexturedRun(&s_spanRuns[i], entry, color);
    s_blendRects[s_primitiveCount++] = bounds;
    s_blending = semi;
    tick.spanPrimitives++;
    tick.spanRuns += spans.count;
    return VITA_GPU_OK;
}

static VitaGpuResult QueueTexturedSpans(const RenderCtx *ctx, const RVert v[4],
                                       int page, int clut, int r, int g, int b, int semi, int abr) {
    return QueueTexturedSpansWithStep(ctx, v, page, clut, r, g, b, semi, abr, 4);
}

#ifdef VH_VITA_WIDESCREEN
static int NeedsDither(const RenderCtx *ctx, int textured, int r, int g, int b);

VitaGpuResult PC_VitaGpuPortrait(const RenderCtx *ctx, const RVert v[4],
                               int r, int g, int b, int page, int clut) {
    static int exact = -1;
    if (exact < 0) {
        const char *setting = getenv("VH_PORTRAIT_EXACT");
        exact = setting && !strcmp(setting, "1");
        PC_LOG("[gxm-portraits] exact=%d\n", exact);
    }
    if (!exact || TrcRecording() || TrcReplaying())
        return PC_VitaGpuQuad(ctx, v, r, g, b, 1, page, clut, 0, 0);
    if (NeedsDither(ctx, 1, r, g, b)) return VITA_GPU_DITHER;
    /* A slope of at most one texel per native pixel keeps all four HD
     * samples in that pixel's texel. Steeper steps split into smaller runs. */
    return QueueTexturedSpansWithStep(ctx, v, page, clut, r, g, b, 0, 0, 1);
}
#endif


typedef struct { int uMin, uMax, vMin, vMax; } SourceBounds;
static void AddAxisBounds(int *min, int *max, u32 first, u32 step, int width) {
    int64_t last = (int64_t)first + (int64_t)(int32_t)step * (width - 1);
    if (last < 0 || last > UINT32_MAX) {
        *min = 0;
        *max = 255;
    } else {
        int a = first >> 24, b = (u32)last >> 24;
        *min = SDL_min(*min, SDL_min(a, b));
        *max = SDL_max(*max, SDL_max(a, b));
    }
}

static void CollectSourceBounds(void *arg, int x, int y, int width,
                                u32 u, u32 v, u32 du, u32 dv) {
    SourceBounds *bounds = arg;
    AddAxisBounds(&bounds->uMin, &bounds->uMax, u, du, width);
    AddAxisBounds(&bounds->vMin, &bounds->vMax, v, dv, width);
}

int PC_VitaGpuResolveTexture(const RenderCtx *ctx, const RVert v[4], int page, int clut) {
    SourceBounds uv = {255, -1, 255, -1};
    PC_RasterTriangleSpans(ctx, v[0], v[1], v[2], CollectSourceBounds, &uv);
    PC_RasterTriangleSpans(ctx, v[1], v[2], v[3], CollectSourceBounds, &uv);
    if (uv.uMax < 0) return 1;
    int uLo, uHi, vLo, vHi;
    SampleRange(uv.uMin, uv.uMax - uv.uMin + 1, ctx->twMaskX * 8,
                (ctx->twOffX & ctx->twMaskX) * 8, &uLo, &uHi);
    SampleRange(uv.vMin, uv.vMax - uv.vMin + 1, ctx->twMaskY * 8,
                (ctx->twOffY & ctx->twMaskY) * 8, &vLo, &vHi);
    int depth = (page >> 7) & 3, shift = depth < 2 ? 2 - depth : 0;
    int x = (page & 15) * 64;
    RECT words = {x + (uLo >> shift), ((page >> 4) & 1) * 256 + vLo,
                  (uHi >> shift) - (uLo >> shift) + 1, vHi - vLo + 1};
    RECT palette = {(clut & 63) * 16, (clut >> 6) & 511,
                    depth == 0 ? 16 : depth == 1 ? 256 : 0, 1};
    if (words.x + words.w > PC_GPU_VRAM_W || palette.x + palette.w > PC_GPU_VRAM_W) return 0;
    PC_VitaGpuAccess(&words, 0);
    if (palette.w) PC_VitaGpuAccess(&palette, 0);
    return 1;
}
static void QueueQuad(const RenderCtx *ctx, const RVert v[4], const AtlasEntry *entry,
                      SDL_Color color, float edge, float phaseU, float phaseV) {
    static const unsigned char indices[] = {0, 1, 2, 1, 2, 3};
    for (unsigned i = 0; i < sizeof(indices); i++) {
        const RVert *src = &v[indices[i]];
        SDL_Vertex *dst = &s_vertices[s_count++];
        dst->position = (SDL_FPoint){src->x + ctx->ofsX - s_draw->rect.x + edge,
                                    src->y + ctx->ofsY - s_draw->rect.y + edge};
        dst->color = color;
        dst->tex_coord = (SDL_FPoint){
            (entry ? entry->location.x + src->u - entry->uv.x + phaseU : 0.5f) / ATLAS_SIZE,
            (entry ? entry->location.y + src->v - entry->uv.y + phaseV : 0.5f) / ATLAS_SIZE
        };
    }
}

/* Every element of the PS1 dither matrix is in [-4,3]. These input
 * channels quantize to the same five bits at every screen coordinate. */
static int DitherInvariant(int c) { return c <= 4 || c >= 252 || (c & 7) == 4; }
static int NeedsDither(const RenderCtx *ctx,int textured,int r,int g,int b) {
    return ctx->dither && (textured || !DitherInvariant(r) || !DitherInvariant(g) || !DitherInvariant(b));
}

static int IrregularQuad(const RVert v[4]) {
    return v[1].x <= v[0].x || v[2].y <= v[0].y ||
        v[0].x != v[2].x || v[1].x != v[3].x || v[0].y != v[1].y || v[2].y != v[3].y;
}
static int NeedsExactUV(const RVert v[4]) {
    int w = v[1].x - v[0].x, h = v[2].y - v[0].y;
    int du = v[1].u - v[0].u, dv = v[2].v - v[0].v;
    return v[0].u != v[2].u || v[1].u != v[3].u || v[0].v != v[1].v ||
        v[2].v != v[3].v || (du && du != w && du != -w) || (dv && dv != h && dv != -h);
}

#ifndef VH_VITAGL
static VitaGpuResult QueueAffineUv(const RenderCtx *ctx, const RVert v[4],
                                   int page, int clut, int r, int g, int b, int semi, int abr, int panoramaShift) {
    const RECT *clip = &s_draw->rect;
#ifdef VH_VITA_WIDESCREEN
    RECT aperture = *clip;
    if (s_wide.staging) {
        aperture.x -= 54;
        aperture.w += 108;
        clip = &aperture;
    }
#endif
    const int right = clip->x + clip->w, bottom = clip->y + clip->h;
    unsigned leftCount = 0, rightCount = 0, topCount = 0, bottomCount = 0;
    for (int i = 0; i < 4; ++i) {
        int x = v[i].x + ctx->ofsX, y = v[i].y + ctx->ofsY;
        leftCount += x < clip->x; rightCount += x >= right;
        topCount += y < clip->y; bottomCount += y >= bottom;
    }
    if (leftCount == 4 || rightCount == 4 || topCount == 4 || bottomCount == 4)
        return VITA_GPU_EMPTY;
    if (!s_affineEnabled) return VITA_GPU_WRAP; /* use the exact span/CPU fallback */

    const RVert tri[2][3] = {{v[0], v[1], v[2]}, {v[1], v[2], v[3]}};
    const RVert (*uvTri)[3] = tri;
#ifdef VH_VITA_60FPS
    RVert original[2][3];
    if (s_fps.originalVerts) {
        const RVert *source = s_fps.originalVerts;
        original[0][0] = source[0]; original[0][1] = source[1]; original[0][2] = source[2];
        original[1][0] = source[1]; original[1][1] = source[2]; original[1][2] = source[3];
        uvTri = original;
    }
#endif
    long long uv[2][3][2];
    int valid[2];
    int u0 = 255, u1 = 0, v0 = 255, v1 = 0;
    for (int t = 0; t < 2; ++t) {
        valid[t] = PC_RasterTriangleUv(uvTri[t], uv[t]);
        if (!valid[t]) continue;
        for (int j = 0; j < 3; ++j) {
            uv[t][j][0] -= panoramaShift;
            long long uq = uv[t][j][0], vq = uv[t][j][1];
            /* Right tile edge is exclusive. Do not allocate or sample the
             * column immediately following the 128-pixel repeat. */
            if (panoramaShift && tri[t][j].x == v[1].x) uq--;
            if (uq < 0 || vq < 0 || uq >= 256 * PC_RASTER_UV_ONE || vq >= 256 * PC_RASTER_UV_ONE)
                return VITA_GPU_WRAP;
            int u = (int)uq / PC_RASTER_UV_ONE, v = (int)vq / PC_RASTER_UV_ONE;
            u0 = SDL_min(u0, u); u1 = SDL_max(u1, u);
            v0 = SDL_min(v0, v); v1 = SDL_max(v1, v);
        }
    }
    if (!valid[0] && !valid[1]) return VITA_GPU_EMPTY;
    VitaGpuResult failure;
    const AtlasEntry *entry = FindTexture(&(SDL_Rect){u0, v0, u1-u0+1, v1-v0+1},
                                         ctx, page, clut, r, g, b, 0, !semi, &failure);
    if (!entry) return failure;
    if (semi && entry->hasSTP) return VITA_GPU_ABR0 + abr;
    SDL_Color tile = {entry->location.x & 255, entry->location.x >> 8,
                      entry->location.y & 255, entry->location.y >> 8};
    const float scale = 1.0f / (PC_RASTER_UV_ONE * ATLAS_SIZE);
    for (int t = 0; t < 2; ++t) {
        if (!valid[t]) continue;
        for (int j = 0; j < 3; ++j) {
            const RVert *p = &tri[t][j];
            s_vertices[s_count++] = (SDL_Vertex){
                {p->x + ctx->ofsX - s_draw->rect.x + (panoramaShift ? 0.0f : 0.5f),
                 p->y + ctx->ofsY - s_draw->rect.y + 0.5f},
                tile, {(uv[t][j][0] - entry->uv.x * PC_RASTER_UV_ONE) * scale,
                       (uv[t][j][1] - entry->uv.y * PC_RASTER_UV_ONE) * scale}
            };
        }
    }
    ++s_affineQuads;
    ++s_primitiveCount;
    return VITA_GPU_OK;
}
#endif

VitaGpuResult PC_VitaGpuQuad(const RenderCtx *ctx, const RVert v[4],
                            int r, int g, int b, int textured, int page, int clut, int semi, int abr) {
    const AtlasEntry *entry = NULL;
    if (s_count > MAX_VERTS - 6) return VITA_GPU_CAPACITY;
    if (NeedsDither(ctx,textured,r,g,b) && (textured || !semi || !s_blendEnabled)) return VITA_GPU_DITHER;
    if (!textured && semi) return VITA_GPU_ABR0 + abr;
    if (textured) {
        VitaGpuResult failure;
#ifndef VH_VITAGL
        const RVert *shape = v;
#ifdef VH_VITA_60FPS
        if (s_fps.originalVerts) shape = s_fps.originalVerts;
#endif
        if ((IrregularQuad(shape) || NeedsExactUV(shape)) &&
            (v[0].u != v[1].u || v[0].u != v[2].u || v[0].u != v[3].u ||
             v[0].v != v[1].v || v[0].v != v[2].v || v[0].v != v[3].v)) {
            failure = QueueAffineUv(ctx, v, page, clut, r, g, b, semi, abr, 0);
#ifdef VH_VITA_WIDESCREEN
            if (s_wide.staging) return failure;
#endif
            if (failure != VITA_GPU_WRAP) return failure;
            if (semi) return VITA_GPU_ABR0 + abr;
            if (!s_texturedSpans) return VITA_GPU_BLEND_SHAPE;
            failure = QueueTexturedSpans(ctx, v, page, clut, r, g, b, 0, abr);
            s_uvSpanQuads += failure == VITA_GPU_OK;
            return failure;
        }
#endif
        entry = QuadTexture(ctx, v, page, clut, r, g, b, 0, !semi, &failure);
        if (!entry) {
#ifdef VH_VITA_WIDESCREEN
            if (s_wide.staging) return failure;
#endif
            if (failure == VITA_GPU_WRAP && s_texturedSpans) {
                if (semi) return VITA_GPU_ABR0 + abr;
                return QueueTexturedSpans(ctx, v, page, clut, r, g, b, 0, abr);
            }
            return failure;
        }
        if (semi && entry->hasSTP) return VITA_GPU_ABR0 + abr;
    }
    SDL_Color color = entry ? (SDL_Color){255, 255, 255, 255} :
                              (SDL_Color){Expand(r >> 3), Expand(g >> 3), Expand(b >> 3), 255};
    QueueQuad(ctx, v, entry, color, 0.5f, 0.5f, 0.5f);
#ifdef VH_MULTICORE_V2
    /* GXM positions for this path include a half-native-pixel bias.
     * Require the white-atlas quad to cover all 2x sample centers. */
    if ((s_hiresOpaque
#ifdef VH_VITA_60FPS
         || !s_hiresEnabled
#endif
        ) && !textured && !IrregularQuad(v) &&
        v[0].x + ctx->ofsX < s_draw->rect.x &&
        v[0].y + ctx->ofsY < s_draw->rect.y &&
        v[3].x + ctx->ofsX >= s_draw->rect.x + WIDTH &&
        v[3].y + ctx->ofsY >= s_draw->rect.y + HEIGHT)
        s_hiresCompleteOverwrite = 1;
#endif
    s_directQuads += textured;
    s_primitiveCount++;
    return VITA_GPU_OK;
}

#ifdef VH_VITA_WIDESCREEN
VitaGpuResult PC_VitaGpuPanorama(const RenderCtx *ctx, const RVert v[4],
                               int r, int g, int b, int page, int clut) {
    int span = v[1].u - v[0].u;
    if (!s_panoramaFix || !s_affineEnabled || ctx->dither || IrregularQuad(v) ||
        v[1].x - v[0].x != WIDE_PANORAMA_PERIOD || span <= 0 || span > WIDE_PANORAMA_PERIOD ||
        v[0].u != v[2].u || v[1].u != v[3].u || v[0].v != v[1].v || v[2].v != v[3].v)
        return PC_VitaGpuQuad(ctx, v, r, g, b, 1, page, clut, 0, 0);
    if (s_count > MAX_VERTS - 6) return VITA_GPU_CAPACITY;
    return QueueAffineUv(ctx, v, page, clut, r, g, b, 0, 0,
                         PC_VitaPanoramaUvShift(span, PC_RASTER_UV_ONE));
}
#endif

VitaGpuResult PC_VitaGpuBlendQuad(const RenderCtx *ctx, const RVert v[4],
                                 int r, int g, int b, int textured, int page, int clut, int abr) {
    if (!s_blendEnabled) return VITA_GPU_BLEND_UNAVAILABLE;
    if (s_count > MAX_VERTS - 6) return VITA_GPU_CAPACITY;
    if (NeedsDither(ctx,textured,r,g,b) && (textured || !s_flatPolygons)) return VITA_GPU_DITHER;
    int w = v[1].x - v[0].x, h = v[2].y - v[0].y;
    int du = v[1].u - v[0].u, dv = v[2].v - v[0].v;
    int irregular = IrregularQuad(v), skewedUV = textured && NeedsExactUV(v);
    if (textured && (irregular || skewedUV)) {
        return s_texturedSpans ? QueueTexturedSpans(ctx, v, page, clut, r, g, b, 1, abr)
                               : VITA_GPU_BLEND_SHAPE;
    }
    if (irregular) {
        if (!s_flatPolygons) return VITA_GPU_BLEND_SHAPE;
        /* The two hardware triangles must not blend the same pixel twice
         * against one snapshot. Their opposite vertices straddle edge 1-2. */
        int64_t dx=v[2].x-v[1].x, dy=v[2].y-v[1].y;
        int64_t a=dx*(v[0].y-v[1].y)-dy*(v[0].x-v[1].x);
        int64_t b=dx*(v[3].y-v[1].y)-dy*(v[3].x-v[1].x);
        if ((a>0 && b>0) || (a<0 && b<0)) return VITA_GPU_BLEND_FOLDED;
    }
    SDL_Rect rect = {v[0].x + ctx->ofsX, v[0].y + ctx->ofsY, w, h};
    if (irregular) {
        int l=v[0].x, r=l, t=v[0].y, b=t;
        for (int i=1;i<4;i++) {
            l=SDL_min(l,v[i].x); r=SDL_max(r,v[i].x);
            t=SDL_min(t,v[i].y); b=SDL_max(b,v[i].y);
        }
        rect=(SDL_Rect){l+ctx->ofsX,t+ctx->ofsY,r-l,b-t};
    }
#ifdef VH_VITA_WIDESCREEN
    if (s_wide.staging && irregular) rect = (SDL_Rect){rect.x-1,rect.y-1,rect.w+2,rect.h+2};
#endif
    for (int i = 0; i < s_primitiveCount; i++)
        if (SDL_HasIntersection(&rect, &s_blendRects[i])) return VITA_GPU_BLEND_OVERLAP;
    VitaGpuResult failure;
    const AtlasEntry *entry = textured ? QuadTexture(ctx, v, page, clut, r, g, b, 1, 0, &failure) : NULL;
    if (textured && !entry) {
        if (failure == VITA_GPU_WRAP && s_texturedSpans) {
            return QueueTexturedSpans(ctx, v, page, clut, r, g, b, 1, abr);
        }
        return failure;
    }
    SDL_Color color = {Expand(r >> 3), Expand(g >> 3), Expand(b >> 3), abr + (textured ? 0 : 4)};
    if (!textured && ctx->dither) color=(SDL_Color){r,g,b,abr+12};
    s_blendRects[s_primitiveCount++] = rect;
    QueueQuad(ctx, v, entry, color, irregular ? 0.5f : 0.0f, du < 0 ? 1.0f : du == 0 ? 0.5f : 0.0f,
              dv < 0 ? 1.0f : dv == 0 ? 0.5f : 0.0f);
    s_blending = 1;
    return VITA_GPU_OK;
}

static int SeedSurface(SDL_Texture **source, const SceGxmTexture **sampler) {
    unsigned short (*vram)[PC_GPU_VRAM_W] = PC_GpuVramRaw();
    PcProfileTime timer;
    if (s_draw->valid) {
        *source = s_draw->buffers[s_draw->front].texture;
        *sampler = s_draw->buffers[s_draw->front].sampler;
        return 1;
    }
    if (!s_seed) s_seed = MakeTexture(SDL_TEXTUREACCESS_STREAMING, WIDTH, HEIGHT, SDL_BLENDMODE_NONE, &s_seedSampler);
    if (!s_seed) return 0;
    FinishGpu(); /* the seed texture may still be sampled by an older submitted scene */
    timer = PC_PROFILE_START();
    for (int y = 0; y < HEIGHT; y++)
        for (int x = 0; x < WIDTH; x++) {
            unsigned c = vram[s_draw->rect.y + y][s_draw->rect.x + x];
            s_upload[y * WIDTH + x] = PackABGR(c & 31, (c >> 5) & 31, (c >> 10) & 31,
                                               (c & 0x8000) ? 0 : 255);
        }
    tick.uploads++; tick.uploadBytes += WIDTH*HEIGHT*4;
    tick.seedUploads++; tick.seedBytes += WIDTH*HEIGHT*4;
    int result = BenchCheck("SDL_UpdateTexture(seed)",
                            SDL_UpdateTexture(s_seed, NULL, s_upload, WIDTH * sizeof(*s_upload)));
    PC_PROFILE_END(PCP_GXM_SEED, timer);
    PC_PROFILE_END(PCP_GXM_UPLOAD, timer);
    *source = s_seed;
    *sampler = s_seedSampler;
    return result == 0;
}

#ifdef VH_VITA_HIRES_FAST
static void DisableHiRes(const char *reason) {
    s_hiresEnabled = 0;
    PC_LOG("[gxm-hires] active=320x240 reason=%s mappedColorBytes=%u\n", reason, s_hiresColorBytes);
}

#ifdef VH_MULTICORE_V2
/* All staged vertex positions are in native target units. When every
 * vertex is strictly beyond the same edge, the mirror has no fragments. */
static int HiResBatchOutside(void) {
    const SDL_FPoint first = s_vertices[0].position;
    if (first.x < 0) {
        for (int i = 1; i < s_count; i++) if (s_vertices[i].position.x >= 0) return 0;
    } else if (first.x > WIDTH) {
        for (int i = 1; i < s_count; i++) if (s_vertices[i].position.x <= WIDTH) return 0;
    } else if (first.y < 0) {
        for (int i = 1; i < s_count; i++) if (s_vertices[i].position.y >= 0) return 0;
    } else if (first.y > HEIGHT) {
        for (int i = 1; i < s_count; i++) if (s_vertices[i].position.y <= HEIGHT) return 0;
    } else {
        return 0;
    }
    return 1;
}
#endif

static void IssueHiRes(SDL_Texture *nativeSeed, const SceGxmTexture *nativeSampler, int fastTargets) {
    HiResPage *page = &s_draw->hires;
#ifdef VH_MULTICORE_V2
    /* Keep an unseeded page on the normal path. A valid page can retain its
     * front color target when all geometry is outside it. */
    if (s_hiresOpaque && page->valid && HiResBatchOutside()) {
        s_hiresScenesOmitted++;
        if (s_benchInDraw) s_hiresBenchScenesOmitted++;
        return;
    }
#endif
    int next = page->front ^ 1;
    ColorSurface *out = &page->buffers[next];
    const ColorSurface *front = &page->buffers[page->front];
    SDL_Texture *seed = page->valid ? front->texture : nativeSeed;
    s_hiresDraw.seedSampler = page->valid ? front->sampler : nativeSampler;
#ifdef VH_MULTICORE_V2
    s_hiresDraw.skipSeed = s_hiresCompleteOverwrite && !s_blending;
#endif
    PcProfileTime timer = PC_PROFILE_START();
    if (!s_hiresDraw.stream || !s_hiresDraw.indices || s_hiresDraw.nativeDraws != 2 ||
        !s_hiresDraw.seedSampler || !s_atlasSampler) {
        BenchCheck("2x native vertex stream capture", -1);
        DisableHiRes("native stream or sampler unavailable");
        return;
    }
    if (s_benchInDraw) s_benchTargets++;
    int rc = SDL_SetRenderTarget(s_renderer, out->texture);
    if (!rc) {
        s_gpuIdle = 0;
        s_hiresDraw.replay = 1;
        rc = SDL_RenderCopy(s_renderer, seed, NULL, NULL);
        /* Flush while the captured geometry and shader bindings are live. */
        if (fastTargets) {
            if (SDL_RenderFlush(s_renderer)) rc = -1;
        } else {
            if (s_benchInDraw) s_benchTargets++;
            if (SDL_SetRenderTarget(s_renderer, NULL)) rc = -1;
        }
        s_hiresDraw.replay = 0;
    }
    PC_PROFILE_END(PCP_GXM_HIRES, timer);
    if (rc || s_hiresDraw.error || s_hiresDraw.mirrorDraws != 1) {
        PC_LOG("[gxm-hires] replay failed SDL=%d GXM=0x%x draws=%u error=%s\n",
               rc, (unsigned)s_hiresDraw.error, s_hiresDraw.mirrorDraws, SDL_GetError());
        BenchCheck("2x batch submission", rc ? rc : s_hiresDraw.error ? s_hiresDraw.error : -1);
        DisableHiRes("2x batch submission failed");
        return;
    }
    s_hiresBatches++;
    s_hiresBlends += s_blending;
    s_hiresSeeds += !page->valid;
#ifdef VH_MULTICORE_V2
    s_hiresOmitted += s_hiresDraw.skipSeed;
    if (s_benchInDraw) s_hiresBenchOmitted += s_hiresDraw.skipSeed;
#endif
    if (s_benchInDraw) {
        s_hiresBenchBatches++;
        s_hiresBenchBlends += s_blending;
        s_hiresBenchSeeds += !page->valid;
    }
    page->front = next;
    page->valid = 1;
}
#endif

int PC_VitaGpuSubmit(void) {
    int next = s_draw->front ^ 1, result;
    ColorSurface *out = &s_draw->buffers[next];
    SDL_Texture *seed = NULL;
    const SceGxmTexture *sampler = NULL;
    int omitSeed = 0;
#ifdef VH_VITA_60FPS
    /* A proven complete opaque overwrite needs no prior native pixels.
     * Keep the separate destination so fallback retains the old page. */
    omitSeed = !s_hiresEnabled && s_hiresCompleteOverwrite && !s_blending &&
               !TrcBenchActive() && !TrcRecording() && !TrcReplaying();
#endif
    PcProfileTime timer, blendTimer;
    if (!s_count) return 0;
#ifdef VH_MULTICORE_V2
    PC_SpuPollRefill();
#endif
    PcProfileTime acquire = PC_PROFILE_START();
    if (!out->texture && !MakeDrawTarget(out, WIDTH, HEIGHT)) return 0;
    PC_PROFILE_END(PCP_GXM_ACQUIRE, acquire);
#ifdef VH_VITA_HIRES_FAST
    RefreshHiRes(s_draw);
#endif
    if (!omitSeed && !SeedSurface(&seed, &sampler)) return 0;
#ifndef VH_VITAGL
    if ((s_blending && !sampler) || ((s_blending || s_affineQuads) && !s_atlasSampler)) {
        BenchCheck("blend sampler capture", -1);
        return 0;
    }
#endif
    timer = PC_PROFILE_START();
    s_gpuIdle = 0;
    if (s_benchInDraw) s_benchTargets++;
    int targetError = SDL_SetRenderTarget(s_renderer, out->texture);
    PC_PROFILE_END(PCP_GXM_ACQUIRE, timer);
    if (BenchCheck("SDL_SetRenderTarget(draw page)", targetError)) return 0;
    PcProfileTime queue = PC_PROFILE_START();
    blendTimer = s_blending ? PC_PROFILE_START() : 0;
#ifdef VH_VITAGL
    result = SDL_RenderCopy(s_renderer, seed, NULL, NULL);
    if (!result) result = s_blending ? VglBlendGeometry(s_atlas,seed,s_vertices,s_count) : VglGeometry(s_atlas,s_vertices,s_count);
    PC_PROFILE_END(PCP_GXM_QUEUE, queue);
    PcProfileTime endScene = PC_PROFILE_START();
    if (VglTarget(NULL)) result = -1;
    PC_PROFILE_END(PCP_GXM_END_SCENE, endScene);
#else
#ifdef VH_VITA_HIRES_FAST
    if (s_hiresEnabled) {
        memset(&s_hiresDraw, 0, sizeof(s_hiresDraw));
        s_hiresDraw.capture = 1;
    }
#endif
    if (s_blending || s_affineQuads) {
        s_blendPass.background = s_blending ? sampler : NULL;
        s_blendPass.affine = !s_blending && s_affineQuads;
        s_blendPass.noSeed = omitSeed;
        s_blendPass.draws = s_blendPass.result = 0;
        s_blendPass.count = s_count;
    }
    result = omitSeed ? 0 : BenchCheck("SDL_RenderCopy(seed)", SDL_RenderCopy(s_renderer, seed, NULL, NULL));
    if (!result)
        result = BenchCheck("SDL_RenderGeometry", SDL_RenderGeometry(s_renderer, s_atlas, s_vertices, s_count, NULL, 0));
    PC_PROFILE_END(PCP_GXM_QUEUE, queue);
    PcProfileTime endScene = PC_PROFILE_START();
    int fastTargets = TrcFastTargets();
#ifdef VH_VITA_FAST_GAMEPLAY
    if (!TrcBenchActive()) fastTargets = s_gameFastTargets;
#endif
    if (fastTargets) {
        /* Submit against the current offscreen target before changing the
         * blend bindings. The next batch can switch offscreen-to-offscreen. */
        if (BenchCheck("SDL_RenderFlush(blend batch)", SDL_RenderFlush(s_renderer))) result = -1;
    } else {
        if (s_benchInDraw) s_benchTargets++;
        if (BenchCheck("SDL_SetRenderTarget(display)", SDL_SetRenderTarget(s_renderer, NULL))) result = -1;
    }
    PC_PROFILE_END(PCP_GXM_END_SCENE, endScene);
#ifdef VH_VITA_HIRES_FAST
    s_hiresDraw.capture = 0;
#endif
    if (s_blending || s_affineQuads) {
        if (s_blendPass.draws != (omitSeed ? 1u : 2u) || s_blendPass.result) {
            BenchCheck("geometry shader contract (SDL queue draw count)", -1);
            if (s_blendPass.affine) {
                PC_LOG("[gxm] disabling affine UV shader after draw error\n");
                s_affineEnabled = 0;
            } else {
                PC_LOG("[gxm] disabling blend shader after draw error\n");
                s_blendEnabled = 0;
            }
            result = -1;
        }
        s_blendPass.background = NULL;
        s_blendPass.affine = s_blendPass.noSeed = 0;
    }
#endif
    if (s_benchFailed) return 0;
    PC_PROFILE_END(PCP_GXM_BLEND_SUBMIT, blendTimer);
    PC_PROFILE_END(PCP_GXM_SUBMIT, timer);
    if (result) return 0;
    tick.batches++; tick.shaders += s_blending;
    tick.affineQuads += s_affineQuads;
    tick.directQuads += s_directQuads;
    tick.uvSpanQuads += s_uvSpanQuads;
    s_draw->front = next;
    s_draw->valid = s_draw->dirty = 1;
#ifdef VH_VITA_HIRES_FAST
    if (s_hiresEnabled) IssueHiRes(seed, sampler, fastTargets);
#endif
    InvalidateAtlas(&s_draw->rect);
    if (s_stats.last == 2) { s_stats.frameTransitions++; tick.cpuToGpu++; }
    s_stats.last = 1;
    s_stats.usedGpu = 1;
    s_stats.gpu += s_primitiveCount;
    if (s_blending) s_stats.blendGpu += s_primitiveCount;
    return 1;
}

void PC_VitaGpuBenchDraw(unsigned draw, unsigned tickNumber) {
    s_benchDraw = draw;
    s_benchTick = tickNumber;
    s_benchPrimitive = 0;
    SDL_ClearError();
}
void PC_VitaGpuBenchBatch(unsigned primitive) { s_benchPrimitive = primitive; }
int PC_VitaGpuBenchFailed(void) { return s_benchFailed; }
int PC_VitaGpuBenchHasBlendDraws(void) { return s_benchBatches && s_benchBlends; }
int PC_VitaGpuBenchHasDensePatches(void) { return s_benchDenseEffectPatches != 0; }
void PC_VitaGpuDenseEffectPatch(void) {
    s_denseEffectPatches++;
    if (s_benchCounting) s_benchDenseEffectPatches++;
}
void PC_VitaGpuBenchPresenting(int present) { s_benchPresenting = present; }

void PC_VitaGpuBenchDrawStart(void) {
    if (!s_benchCounting) return;
    s_benchPrepBytes += tick.uploadBytes;
    s_benchPrepUploads += tick.uploads;
    s_benchPrepWaits += tick.waits;
    s_benchPrepReads += tick.readbacks;
    PC_VitaGpuTickBegin();
    s_benchInDraw = 1;
}

void PC_VitaGpuBenchReset(void) {
    s_benchCounting = 1;
    s_benchBegins = s_benchEnds = s_benchDisplayBegins = s_benchTargets = 0;
    s_benchBatches = s_benchWaits = s_benchUploads = s_benchReads = s_benchReadPixels = 0;
    s_benchDenseEffectPatches = 0;
    s_benchBytes = s_benchSeedBytes = s_benchAtlasBytes = s_benchPatchBytes = s_benchPrepBytes = 0;
    s_benchAtlasUploads = s_benchPatchUploads = s_benchInvalidations = 0;
    s_benchAffineQuads = s_benchDirectQuads = s_benchUvSpanQuads = 0;
    s_benchBlends = s_benchSeeds = s_benchPrepUploads = s_benchPrepWaits = s_benchPrepReads = 0;
#ifdef VH_VITA_HIRES_FAST
    s_hiresBenchBatches = s_hiresBenchBlends = s_hiresBenchSeeds = 0;
    s_hiresBenchPatches = s_hiresBenchPatchBytes = 0;
#ifdef VH_MULTICORE_V2
    s_hiresBenchOmitted = s_hiresBenchScenesOmitted = 0;
#endif
#endif
    PC_VitaGpuTickBegin();
}
void PC_VitaGpuBenchEndDraw(void) {
    if (s_renderer && SDL_GetRenderTarget(s_renderer)) {
        if (s_benchInDraw) s_benchTargets++;
        BenchCheck("SDL_SetRenderTarget(end draw)", SDL_SetRenderTarget(s_renderer, NULL));
    }
#ifdef VH_VITA_HIRES_FAST
    if (s_draw) RefreshHiRes(s_draw);
#endif
}
void PC_VitaGpuBenchDrain(void) {
    if (s_enabled) {
        FinishGpu();
        if (s_benchCounting) s_benchWaits += tick.waits;
    }
}
void PC_VitaGpuBenchAccumulate(void) {
    if (s_benchCounting) {
        s_benchBatches += tick.batches;
        s_benchBlends += tick.shaders;
        s_benchAffineQuads += tick.affineQuads;
        s_benchDirectQuads += tick.directQuads;
        s_benchUvSpanQuads += tick.uvSpanQuads;
        s_benchSeeds += tick.seedUploads;
        s_benchSeedBytes += tick.seedBytes;
        s_benchAtlasUploads += tick.atlasUploads;
        s_benchAtlasBytes += tick.atlasBytes;
        s_benchPatchUploads += tick.patchUploads;
        s_benchPatchBytes += tick.patchBytes;
        s_benchInvalidations += tick.invalidations;
        s_benchWaits += tick.waits;
        s_benchUploads += tick.uploads;
        s_benchReads += tick.readbacks;
        s_benchBytes += tick.uploadBytes;
        s_benchReadPixels += tick.readPixels;
    }
    PC_VitaGpuTickBegin();
    s_benchInDraw = 0;
}
void PC_VitaGpuBenchReport(void) {
    s_benchCounting = s_benchInDraw = 0;
    PC_LOG("[bench-gxm] submissions=%u blendPasses=%u targetCalls=%u scenes=%u/%u displayScenes=%u waits=%u"
           " uploads=%u uploadedBytes=%llu readbacks=%u readPixels=%u\n",
           s_benchBatches, s_benchBlends, s_benchTargets, s_benchBegins, s_benchEnds, s_benchDisplayBegins,
           s_benchWaits, s_benchUploads, (unsigned long long)s_benchBytes, s_benchReads, s_benchReadPixels);
    PC_LOG("[bench-uv] affineQuads=%u directTexturedQuads=%u opaqueUvSpanQuads=%u\n",
           s_benchAffineQuads, s_benchDirectQuads, s_benchUvSpanQuads);
    if (s_benchDenseEffectPatches)
        PC_LOG("[bench-dense] orderedNativePatches=%u\n", s_benchDenseEffectPatches);
    PC_LOG("[bench-transfer] seeds=%u seedBytes=%llu atlasUploads=%u atlasBytes=%llu "
           "patchUploads=%u patchBytes=%llu invalidations=%u prepUploads=%u prepBytes=%llu prepWaits=%u prepReads=%u\n",
           s_benchSeeds, (unsigned long long)s_benchSeedBytes, s_benchAtlasUploads,
           (unsigned long long)s_benchAtlasBytes, s_benchPatchUploads,
           (unsigned long long)s_benchPatchBytes, s_benchInvalidations, s_benchPrepUploads,
           (unsigned long long)s_benchPrepBytes, s_benchPrepWaits, s_benchPrepReads);
#ifdef VH_VITA_HIRES_FAST
    unsigned copies = s_hiresBenchBatches;
#ifdef VH_MULTICORE_V2
    copies -= s_hiresBenchOmitted;
#endif
    PC_LOG("[bench-hires] active=%dx%d batches=%u blends=%u nativeSeeds=%u patches=%u patchBytes=%u "
           "nominalCopyBytes=%llu mappedColorBytes=%u\n",
           s_hiresEnabled ? HIRES_WIDTH : WIDTH, s_hiresEnabled ? HIRES_HEIGHT : HEIGHT,
           s_hiresBenchBatches, s_hiresBenchBlends, s_hiresBenchSeeds, s_hiresBenchPatches,
           s_hiresBenchPatchBytes, (unsigned long long)copies * HIRES_WIDTH * HIRES_HEIGHT * 4,
           s_hiresColorBytes);
#ifdef VH_MULTICORE_V2
    PC_LOG("[bench-hires-opaque] enabled=%d copiesOmitted=%u scenesOmitted=%u nominalBytesAvoided=%llu\n",
           s_hiresOpaque, s_hiresBenchOmitted, s_hiresBenchScenesOmitted,
           (unsigned long long)(s_hiresBenchOmitted + s_hiresBenchScenesOmitted) * HIRES_WIDTH * HIRES_HEIGHT * 4);
#endif
#endif
}

/* Catch shader/driver precision, coverage and stream-layout differences on
 * the device before allowing a game frame to use this optional backend. */
static int CheckBlendPrograms(void) {
    const RECT *clip = &s_surfaces[0].rect;
    const RECT patch = {2, clip->y + 2, 12, 10};
    const unsigned page = 8, clut = 40;
    unsigned short (*vram)[PC_GPU_VRAM_W] = PC_GpuVramRaw();
    unsigned short saved[10][12], palette[4], texel[] = {vram[0][512], vram[1][512]};
    RenderCtx ctx = {.clipX = clip->x, .clipY = clip->y, .clipW = clip->w, .clipH = clip->h, .scale = 1};
    RVert quads[2][4][4];
    int ok = 1;
    memcpy(palette, &vram[0][640], sizeof(palette));
    vram[0][512] = 0x3210;
    vram[1][512] = 0x1032;
    vram[0][640] = 0;
    vram[0][641] = 0x001f;
    vram[0][642] = 0x8000;
    vram[0][643] = 0xd7e8;
    for (int y = 0; y < patch.h; y++) {
        memcpy(saved[y], &vram[patch.y + y][patch.x], sizeof(saved[y]));
        for (int x = 0; x < patch.w; x++)
            vram[patch.y + y][patch.x + x] = 0xa441u + x * 0x821u + y * 0x3u;
    }
    for (int kind = 0; kind < 2; kind++) {
        for (int abr = 0; abr < 4; abr++) {
            int x = patch.x + 1 + 5 * kind, y = patch.y + 1 + 2 * abr;
            /* Use positive, flipped and constant UV steps without wrapping. */
            int left = (abr & 1) ? 4 : 0, right = (abr & 1) ? 0 : 4;
            RVert *v = quads[kind][abr];
            v[0] = (RVert){x, y, left, 0};
            v[1] = (RVert){x + 4, y, right, 0};
            v[2] = (RVert){x, y + 2, left, abr == 3 ? 0 : 2};
            v[3] = (RVert){x + 4, y + 2, right, abr == 3 ? 0 : 2};
            if (kind && s_flatPolygons) v[3].x -= 2;
        }
    }
    /* Test the CPU seed first and the completed GXM surface as a second seed. */
    for (int pass = 0; pass < 2 && ok; pass++) {
        ok = PC_VitaGpuBegin(clip);
        for (int kind = 0; kind < 2 && ok; kind++) {
            ctx.dither = kind && s_flatPolygons;
            for (int abr = 0; abr < 4 && ok; abr++)
                ok = PC_VitaGpuBlendQuad(&ctx, quads[kind][abr], 128, 128, 128,
                                         !kind, page, clut, abr) == VITA_GPU_OK;
        }
        if (!ok || !PC_VitaGpuSubmit()) {
            ok = 0;
            break;
        }
        const ColorSurface *surface = &s_draw->buffers[s_draw->front];
        FinishGpu();
        for (int kind = 0; kind < 2; kind++) {
            ctx.dither = kind && s_flatPolygons;
            for (int abr = 0; abr < 4; abr++) {
                const RVert *v = quads[kind][abr];
                FillQuad(&ctx, v[0], v[1], v[2], v[3], 128, 128, 128, !kind, page, clut, 1, abr);
            }
        }
        for (int y = patch.y; y < patch.y + patch.h; y++)
            for (int x = patch.x; x < patch.x + patch.w; x++)
                if (UnpackABGR(surface->pixels[(y - clip->y) * surface->pitch + x]) != vram[y][x])
                    ok = 0;
    }
    for (int y = 0; y < patch.h; y++)
        memcpy(&vram[patch.y + y][patch.x], saved[y], sizeof(saved[y]));
    memcpy(&vram[0][640], palette, sizeof(palette));
    vram[0][512] = texel[0];
    vram[1][512] = texel[1];
    s_surfaces[0].valid = s_surfaces[0].dirty = 0;
    InvalidateAtlas(NULL);
    memset(&s_stats, 0, sizeof(s_stats));
    if (!ok) PC_LOG( "[gxm] 5-bit blend pixel self-test failed\n");
    return ok;
}


static int CheckTexturedSpans(void) {
    const RECT *clip = &s_surfaces[0].rect;
    enum { W = 64, H = 16 };
    unsigned short (*vram)[PC_GPU_VRAM_W] = PC_GpuVramRaw();
    unsigned short saved[H][W], texels[8][64], palette[4];
    const unsigned page = 8, clut = 40;
    RenderCtx ctx = {.clipX = clip->x, .clipY = clip->y, .clipW = clip->w, .clipH = clip->h,
                     .ofsY = clip->y, .scale = 1};
    RVert quads[4][4] = {
        {{0,-2,0,0},{9,1,8,0},{-2,5,0,5},{7,8,8,5}},
        {{17,2,5,1},{25,5,0,0},{15,8,8,7},{24,11,1,6}},
        {{33,0,0,0},{44,1,9,2},{34,10,1,7},{34,10,1,7}},
        {{48,2,251,0},{60,2,262,0},{48,11,251,7},{60,11,262,7}}
    };
    memcpy(palette, &vram[0][640], sizeof(palette));
    vram[0][640] = 0;
    vram[0][641] = 0x12ce;
    vram[0][642] = 0x8000;
    vram[0][643] = 0xdb70;
    for (unsigned y = 0; y < 8; y++) {
        memcpy(texels[y], &vram[y][512], sizeof(texels[y]));
        for (unsigned x = 0; x < 64; x++)
            vram[y][512 + x] = y & 1 ? 0x3210 : 0x1032;
    }
    for (unsigned y = 0; y < H; y++) {
        memcpy(saved[y], &vram[clip->y + y][0], sizeof(saved[y]));
        for (unsigned x = 0; x < W; x++)
            vram[clip->y + y][x] = 0xa411u + x * 0x81u + y * 0x23u;
    }
    int ok = PC_VitaGpuBegin(clip);
    const RVert empty[4] = {{2,2,0,0},{3,2,1,0},{4,2,2,0},{5,2,3,0}};
    if (ok) ok = QueueTexturedSpans(&ctx, empty, page, clut, 128, 128, 128, 1, 0) == VITA_GPU_EMPTY;
    for (int abr = 0; abr < 4 && ok; abr++)
        ok = QueueTexturedSpans(&ctx, quads[abr], page, clut, 128, 112, 96, 1, abr) == VITA_GPU_OK;
    if (ok) ok = PC_VitaGpuSubmit();
    if (ok) {
        FinishGpu();
        const ColorSurface *surface = &s_draw->buffers[s_draw->front];
        for (int abr = 0; abr < 4; abr++) {
            RVert *v = quads[abr];
            FillQuad(&ctx, v[0], v[1], v[2], v[3], 128, 112, 96, 1, page, clut, 1, abr);
        }
        unsigned mismatches = 0;
        for (unsigned y = 0; y < H; y++)
            for (unsigned x = 0; x < W; x++)
                mismatches += UnpackABGR(surface->pixels[y * surface->pitch + x]) != vram[clip->y + y][x];
        if (mismatches) PC_LOG("[gxm] textured span pixel mismatches=%u\n", mismatches);
        ok = mismatches == 0;
    }
    for (unsigned y = 0; y < H; y++) memcpy(&vram[clip->y + y][0], saved[y], sizeof(saved[y]));
    for (unsigned y = 0; y < 8; y++) memcpy(&vram[y][512], texels[y], sizeof(texels[y]));
    memcpy(&vram[0][640], palette, sizeof(palette));
    s_surfaces[0].valid = s_surfaces[0].dirty = 0;
    InvalidateAtlas(NULL);
    memset(&s_stats, 0, sizeof(s_stats));
    return ok;
}
#ifndef VH_VITAGL
static int CheckAffineUv(void) {
    enum { X = 80, W = 144, H = 104, TEXTURE_W = 64, TEXTURE_H = 32 };
    static const RVert quad[][4] = {
        {{120,37,128,0},{128,35,143,0},{112,59,128,15},{137,52,143,15}},
        {{155,21,39,25},{182,27,20,25},{149,42,39,8},{175,51,20,8}},
        {{90,69,12,8},{112,71,29,13},{94,86,8,25},{119,93,32,25}},
        {{138,75,8,1},{150,75,20,1},{138,81,8,7},{150,81,20,7}},
        {{163,70,0,0},{171,70,0,0},{163,77,0,0},{171,77,0,0}}
    };
    const unsigned page = 8, clut = 40;
    DrawSurface *s = &s_surfaces[0];
    RenderCtx ctx = {.clipX = s->rect.x, .clipY = s->rect.y, .clipW = WIDTH, .clipH = HEIGHT,
                     .ofsY = s->rect.y, .scale = 1};
    unsigned short (*vram)[PC_GPU_VRAM_W] = PC_GpuVramRaw();
    unsigned short (*saved)[W] = malloc(H * sizeof(*saved));
    if (!saved) return 0;
    unsigned short tex[TEXTURE_H][TEXTURE_W], palette[4];
    memcpy(palette, &vram[0][640], sizeof(palette));
    vram[0][640] = 0; vram[0][641] = 0x8000;
    vram[0][642] = 0xf7de; vram[0][643] = 0xeed9;
    for (int y = 0; y < TEXTURE_H; ++y) {
        memcpy(tex[y], &vram[y][512], sizeof(tex[y]));
        for (int x = 0; x < TEXTURE_W; ++x)
            vram[y][512+x] = (y & 1 ? 0x2210 : 0x3310) ^ ((x & 1) << 8);
    }
    for (int y = 0; y < H; ++y)
        memcpy(saved[y], &vram[s->rect.y + y][X], sizeof(saved[y]));
    int ok = 1;
    for (int far = 0; far < 2 && ok; ++far) {
        FinishGpu();
        ClearAtlasMetadata();
        s_shelfH = 0;
        s_atlasX = far ? 904 : 4; s_atlasY = far ? 940 : 4;
        s_atlasNeedsReset = 0;
        s->valid = s->dirty = 0;
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x)
                vram[s->rect.y+y][X+x] = (unsigned short)(0xb410u + 19*x + 73*y);
        ok = PC_VitaGpuBegin(&s->rect);
        for (unsigned j = 0; ok && j < sizeof(quad)/sizeof(*quad); ++j)
            ok = PC_VitaGpuQuad(&ctx, quad[j], 117, 117, 117, j != 4, page, clut, 0, 0) == VITA_GPU_OK;
        if (ok) {
            VitaGpuResult failure;
            const AtlasEntry *entry = FindTexture(&(SDL_Rect){0,0,4,1}, &ctx, page, clut, 117,117,117, 0, 0, &failure);
            ok = entry && FindTexture(&(SDL_Rect){1,0,3,1}, &ctx, page, clut, 117,117,117, 0, 1, &failure) == entry;
            if (ok) {
                SDL_Color tile = {entry->location.x & 255, entry->location.x >> 8,
                                  entry->location.y & 255, entry->location.y >> 8};
                static const int indices[] = {0,1,2,1,2,3};
                for (int delta = -1; delta <= 1; ++delta)
                    for (unsigned j = 0; j < sizeof(indices)/sizeof(*indices); ++j) {
                        int corner = indices[j];
                        s_vertices[s_count++] = (SDL_Vertex){
                            {194.5f + 3*delta + (corner & 1), 70.5f + (corner >> 1)}, tile,
                            {(2*PC_RASTER_UV_ONE + delta) / (float)(PC_RASTER_UV_ONE * ATLAS_SIZE),
                             0.5f/ATLAS_SIZE}
                        };
                    }
            }
        }
        if (ok) ok = s_affineQuads == 3 && PC_VitaGpuSubmit();
        if (!ok) break;
        FinishGpu();
        for (unsigned j = 0; j < sizeof(quad)/sizeof(*quad); ++j)
            FillQuad(&ctx, quad[j][0], quad[j][1], quad[j][2], quad[j][3],
                     117, 117, 117, j != 4, page, clut, 0, 0);
        for (int delta = -1; delta <= 1; ++delta) {
            int x = 194 + 3*delta, u = delta < 0 ? 1 : 2;
            FillQuad(&ctx, (RVert){x,70,u,0}, (RVert){x+1,70,u,0},
                     (RVert){x,71,u,0}, (RVert){x+1,71,u,0}, 117,117,117, 1,page,clut, 0,0);
        }
        const ColorSurface *surface = &s->buffers[s->front];
        unsigned mismatches = 0;
        for (int y = 0; y < H; ++y)
            for (int x = X; x < X + W; ++x)
                mismatches += UnpackABGR(surface->pixels[y*surface->pitch+x]) != vram[s->rect.y+y][x];
        PC_LOG("[gxm] affine UV atlas=%s pixel mismatches=%u\n", far ? "far" : "near", mismatches);
        ok = mismatches == 0;
    }
    for (int y = 0; y < H; ++y)
        memcpy(&vram[s->rect.y+y][X], saved[y], sizeof(saved[y]));
    free(saved);
    for (int y = 0; y < TEXTURE_H; ++y)
        memcpy(&vram[y][512], tex[y], sizeof(tex[y]));
    memcpy(&vram[0][640], palette, sizeof(palette));
    s->valid = s->dirty = 0;
    s_atlasNeedsReset = 1;
    memset(&s_stats, 0, sizeof(s_stats));
    return ok;
}
#endif

#ifdef VH_VITA_HIRES_FAST
static int CheckHiRes(void) {
    enum { TEST_W = 48, TEST_H = 20 };
    DrawSurface *s = &s_surfaces[0];
    const RECT *clip = &s->rect;
    RenderCtx ctx = {.clipX = clip->x, .clipY = clip->y, .clipW = WIDTH, .clipH = HEIGHT,
                     .ofsY = clip->y, .scale = 1};
    const RVert triangle[4] = {{-2,0,0,0},{16,0,0,0},{-2,16,0,0},{-2,16,0,0}};
    unsigned short (*vram)[PC_GPU_VRAM_W] = PC_GpuVramRaw();
    unsigned short saved[TEST_H][TEST_W], savedClut[3], savedWords[2];
    const unsigned bg = 5 | (10 << 5) | (12 << 10), solid = 7 | (21 << 5) | (3 << 10);
    const unsigned blend[] = {10 | (7 << 5) | (18 << 10), 21 | (14 << 5) | (31 << 10),
                              6 << 5, 9 | (11 << 5) | (18 << 10)};
    for (int y = 0; y < TEST_H; y++) {
        memcpy(saved[y], &vram[clip->y + y][0], sizeof(saved[y]));
        for (int x = 0; x < TEST_W; x++) vram[clip->y + y][x] = bg;
    }
    memcpy(savedClut, &vram[0][640], sizeof(savedClut));
    memcpy(savedWords, &vram[0][512], sizeof(savedWords));
    vram[0][512] = 0x0210; vram[0][513] = 0;
    vram[0][640] = 0; vram[0][641] = 0x8000 | 16 | (4 << 5) | (24 << 10); vram[0][642] = solid;
    InvalidateAtlas(NULL);
    s->valid = s->dirty = 0;
    int geometry = PC_VitaGpuBegin(clip) &&
        PC_VitaGpuQuad(&ctx, triangle, 248, 0, 0, 0, 0, 0, 0, 0) == VITA_GPU_OK &&
        PC_VitaGpuSubmit() && s_hiresEnabled;
    const RVert affine[4] = {{20,12,0,0},{28,12,4,0},{20,16,0,0},{28,16,4,0}};
    int texture = geometry && PC_VitaGpuBegin(clip) &&
        PC_VitaGpuQuad(&ctx, affine, 128, 128, 128, 1, 8, 40, 0, 0) == VITA_GPU_OK &&
        s_affineQuads == 1 && PC_VitaGpuSubmit() && s_hiresEnabled && PC_VitaGpuBegin(clip);
    for (int abr = 0; abr < 4 && texture; abr++) {
        int x = 20 + 6 * abr;
        RVert quad[4] = {{x,0,0,0},{x+4,0,4,0},{x,4,0,0},{x+4,4,4,0}};
        texture = PC_VitaGpuBlendQuad(&ctx, quad, 128, 128, 128, 1, 8, 40, abr) == VITA_GPU_OK;
    }
    texture = texture && PC_VitaGpuSubmit() && s_hiresEnabled;
    unsigned edgeCells = 0;
    int patch = 0;
    FinishGpu();
    if (texture) {
        const ColorSurface *out = &s->hires.buffers[s->hires.front];
        const uint32_t *pixels = out->pixels;
        unsigned pitch = out->pitch;
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++) {
                const uint32_t *cell = pixels + 2 * (y * pitch + x);
                unsigned covered = (UnpackABGR(cell[0]) == 31) + (UnpackABGR(cell[1]) == 31) +
                                   (UnpackABGR(cell[pitch]) == 31) + (UnpackABGR(cell[pitch + 1]) == 31);
                edgeCells += covered && covered < 4;
            }
        geometry = edgeCells > 0 && UnpackABGR(pixels[4 * pitch]) == 31 &&
                   UnpackABGR(pixels[30 * pitch + 30]) == bg;
        texture &= UnpackABGR(pixels[26 * pitch + 46]) == (vram[0][641] & 0x7fff) &&
                   UnpackABGR(pixels[26 * pitch + 48]) == solid;
        for (int abr = 0; abr < 4; abr++) {
            int x = 2 * (20 + 6 * abr);
            const unsigned expected[] = {bg, 0x8000 | blend[abr], solid, bg};
            for (int i = 0; i < 8; i++)
                texture &= UnpackABGR(pixels[3 * pitch + x + i]) == expected[i / 2];
        }
        const RECT pixel = {1, clip->y + 1, 1, 1};
        const RECT srcPixel = {2, clip->y + 1, 1, 1};
        const uint32_t keep = pixels[8 * pitch + 8];
        const RVert feedbackQuad[4] = {{45,6,2,17},{46,6,3,17},{45,7,2,18},{46,7,3,18}};
        /* A 15-bit texture sourced from the active draw page must remain a
         * native feedback operation. It must not sample the display mirror. */
        int feedback = PC_VitaGpuBegin(clip) &&
            PC_VitaGpuQuad(&ctx, feedbackQuad, 128, 128, 128, 1, 0x100, 0, 0, 0) == VITA_GPU_FEEDBACK;
        PC_VitaGpuAccess(&srcPixel, 0);
        patch = feedback && vram[srcPixel.y][srcPixel.x] == 31;
        PC_VitaGpuAccess(&pixel, 2);
        vram[pixel.y][pixel.x] = 0x8007;
        RefreshHiRes(s);
        patch &= UnpackABGR(pixels[2 * pitch + 2]) == 0x8007 &&
                 UnpackABGR(pixels[2 * pitch + 3]) == 0x8007 &&
                 UnpackABGR(pixels[3 * pitch + 2]) == 0x8007 &&
                 UnpackABGR(pixels[3 * pitch + 3]) == 0x8007 && pixels[8 * pitch + 8] == keep;
    }
#ifdef VH_VITA_WIDESCREEN
    if (texture && patch) {
        /* Exercise the full-page invalidation used by a dense OT and verify
         * its reconstructed center before any further GXM scene is issued. */
        const HiResPage *other = &s_surfaces[1].hires;
        int otherValid = other->valid, otherFront = other->front;
        RECT bounds = *clip;
        int dense = PC_VitaGpuPatchBegin(clip, &bounds);
        if (dense) {
            vram[clip->y + 1][1] = 0x8007;
            PC_VitaGpuPatchEnd(&bounds);
            dense = !s->hires.valid;
            bounds = (RECT){1, clip->y + 1, 1, 1};
            PC_VitaGpuDensePatchBounds(clip, &bounds);
            dense &= bounds.w == WIDTH && bounds.h == HEIGHT;
            PC_VitaGpuDensePatchCenter(clip);
            const ColorSurface *out = &s->hires.buffers[s->hires.front];
            dense &= s->hires.valid && !s->hires.damageCount &&
                     other->valid == otherValid && other->front == otherFront;
            for (int y = 0; dense && y < HEIGHT; y++)
                for (int x = 0; dense && x < WIDTH; x++) {
                    const uint32_t *cell = out->pixels + 2 * (y * out->pitch + x);
                    unsigned pixel = vram[clip->y + y][x];
                    dense &= UnpackABGR(cell[0]) == pixel && UnpackABGR(cell[1]) == pixel &&
                             UnpackABGR(cell[out->pitch]) == pixel &&
                             UnpackABGR(cell[out->pitch + 1]) == pixel;
                }
        }
        s_wide.pageDense[0] = 0;
        s_wide.denseCenters = 0;
        PC_LOG("[gxm-dense] fullPageCenterSelfTest=%d\n", dense);
        patch &= dense;
    }
#endif
#ifdef VH_MULTICORE_V2
    if (s_hiresOpaque && texture && patch) {
        const RVert full[4] = {{-1,-1,0,0},{WIDTH,-1,0,0},{-1,HEIGHT,0,0},{WIDTH,HEIGHT,0,0}};
        unsigned skipped = s_hiresOmitted;
        int overwrite = PC_VitaGpuBegin(clip) &&
            PC_VitaGpuQuad(&ctx, full, 0, 248, 0, 0, 0, 0, 0, 0) == VITA_GPU_OK &&
            PC_VitaGpuSubmit() && s_hiresEnabled && s_hiresOmitted == skipped + 1;
        FinishGpu();
        const ColorSurface *out = &s->hires.buffers[s->hires.front];
        for (int y = 0; overwrite && y < HIRES_HEIGHT; y++)
            for (int x = 0; x < HIRES_WIDTH; x++)
                if (UnpackABGR(out->pixels[y * out->pitch + x]) != (31 << 5)) {
                    overwrite = 0;
                    break;
                }
        const RVert outside[4] = {{-20,1,0,0},{-4,1,0,0},{-20,18,0,0},{-4,18,0,0}};
        unsigned scenes = s_hiresScenesOmitted;
        int front = s->hires.front;
        int offscreen = PC_VitaGpuBegin(clip) &&
            PC_VitaGpuQuad(&ctx, outside, 0, 0, 248, 0, 0, 0, 0, 0) == VITA_GPU_OK &&
            PC_VitaGpuSubmit() && s_hiresEnabled && s_hiresScenesOmitted == scenes + 1 &&
            s->hires.front == front;
        FinishGpu();
        PC_LOG("[gxm-hires-opaque] fullOverwriteSelfTest=%d offscreenSelfTest=%d\n", overwrite, offscreen);
        patch &= overwrite && offscreen;
    }
    s_hiresOmitted = s_hiresScenesOmitted = 0;
#endif
    for (int y = 0; y < TEST_H; y++) memcpy(&vram[clip->y + y][0], saved[y], sizeof(saved[y]));
    memcpy(&vram[0][640], savedClut, sizeof(savedClut));
    memcpy(&vram[0][512], savedWords, sizeof(savedWords));
    s->valid = s->dirty = s->hires.valid = 0;
    s->hires.damageCount = 0;
    InvalidateAtlas(NULL);
    memset(&s_stats, 0, sizeof(s_stats));
    s_hiresBatches = s_hiresBlends = s_hiresSeeds = s_hiresPatches = s_hiresPatchBytes = 0;
    PC_LOG("[gxm-hires] pixel self-test edgeCells=%u clipped=%d CLUT/STP/ABR=%d nativeFeedback/patch=%d\n",
           edgeCells, geometry, texture, patch);
    return geometry && texture && patch;
}

static void StartHiRes(void) {
    if (g_vitaGxmScale == 1) { DisableHiRes("configuration"); return; }
    if (!s_blendEnabled || !s_affineEnabled) { DisableHiRes("required shader self-test"); return; }
    SceKernelFreeMemorySizeInfo before = {.size = sizeof(before)}, after = {.size = sizeof(after)};
    const int measured = sceKernelGetFreeMemorySize(&before) == 0;
    const char *error = "target allocation or mapping failed";
    for (unsigned page = 0; page < 2; page++)
        for (unsigned target = 0; target < 2; target++) {
            ColorSurface *surface = &s_surfaces[page].hires.buffers[target];
            if (!MakeDrawTarget(surface, HIRES_WIDTH, HIRES_HEIGHT) || !surface->sampler) goto fail;
            unsigned bytes = surface->pitch * HIRES_HEIGHT * sizeof(*surface->pixels);
            s_hiresColorBytes += bytes;
            PC_LOG("[gxm-hires] page=%u target=%u size=%dx%d pitchPixels=%u mappedColorBytes=%u\n",
                   page, target, HIRES_WIDTH, HIRES_HEIGHT, surface->pitch, bytes);
        }
    if (measured && sceKernelGetFreeMemorySize(&after) == 0)
        PC_LOG("[gxm-hires] target allocation CDRAM delta=%d free=%d bytes\n",
               before.size_cdram - after.size_cdram, after.size_cdram);
    s_hiresEnabled = 1;
    error = "2x pixel self-test failed";
#ifdef VH_MULTICORE_V2
    const char *opaque = getenv("VH_GXM_HIRES_OPAQUE");
    s_hiresOpaque = opaque && !strcmp(opaque, "1");
    if (s_hiresOpaque && !CheckHiRes()) {
        s_hiresOpaque = 0;
        s_hiresEnabled = 1;
        PC_LOG("[gxm-hires-opaque] using original 2x copy path after self-test failure\n");
    }
    if (!s_hiresOpaque && !CheckHiRes()) goto fail;
#else
    if (!CheckHiRes()) goto fail;
#endif
    PC_LOG("[gxm-hires] active=640x480 mappedColorBytes=%u nativeAuthority=320x240\n", s_hiresColorBytes);
    return;
fail:
    /* A failed 2x allocation or self-test must leave the native backend usable. */
    PC_VitaGpuPrepareDisplay();
    FinishGpu();
    for (unsigned page = 0; page < 2; page++) {
        HiResPage *hires = &s_surfaces[page].hires;
        for (unsigned target = 0; target < 2; target++)
            if (hires->buffers[target].texture) SDL_DestroyTexture(hires->buffers[target].texture);
        memset(hires, 0, sizeof(*hires));
    }
    s_hiresColorBytes = 0;
    DisableHiRes(error);
}
#endif

#ifdef VH_VITA_FAST_GAMEPLAY
int PC_VitaGpuPrepareDisplay(void) {
    if (!s_renderer || !SDL_GetRenderTarget(s_renderer)) return 1;
    PcProfileTime timer = PC_PROFILE_START();
    int rc = SDL_SetRenderTarget(s_renderer, NULL);
    PC_PROFILE_END(PCP_GXM_ACQUIRE, timer);
    if (!rc) return 1;
    static int warned;
    if (!warned) {
        PC_LOG("[gxm-schedule] display target restore failed: %s\n", SDL_GetError());
        warned = 1;
    }
    /* A later presentation may retry. Prefer A for subsequent frames. */
    g_vitaGpuSchedule = 0;
    return 0;
}
#endif

#ifdef VH_VITA_H264
int PC_VitaGpuSyncMovieUpload(SDL_Renderer *renderer) {
    /* SDL's GXM streaming update writes the mapped texture in place.
     * Retire the prior display's readers before that storage is reused. */
    if (!s_context || SDL_RenderFlush(renderer)) return 0;
    PcProfileTime timer = PC_PROFILE_START();
    sceGxmFinish(s_context);
    s_gpuIdle = 1;
    PC_PROFILE_END(PCP_GXM_SYNC, timer);
    return 1;
}
#endif

#ifdef VH_VITA_WIDESCREEN
static SDL_Vertex s_packedWide[MAX_VERTS];

static int PrepareWideVertices(const SDL_Vertex **vertices) {
#ifdef VH_VITA_60FPS
    if (s_fps.active) {
        int count = s_count;
        SDL_Vertex *out = s_vertices;
        if (s_fps.clipCenter) {
            count = 0;
            out = s_packedWide;
            for (int i = 0; i < s_count; i += 3) {
                SDL_Vertex left[4], clipped[5];
                int n = PC_WideClipEdge(s_vertices + i, 3, left, 0, 1);
                n = PC_WideClipEdge(left, n, clipped, WIDTH, 0);
                if (n < 3) continue;
                if (count + 3 * (n - 2) > MAX_VERTS) return -1;
                for (int j = 1; j + 1 < n; ++j) {
                    out[count++] = clipped[0];
                    out[count++] = clipped[j];
                    out[count++] = clipped[j + 1];
                }
            }
        }
        for (int i = 0; i < count; ++i)
            out[i].position.x = (s_fps.scale * out[i].position.x + s_fps.wing) * ((float)WIDTH / s_fps.width);
        *vertices = out;
        return count;
    }
#endif
    if (!s_wide.packed) {
        for (int i = 0; i < s_count; i++) {
            float pixel = s_vertices[i].position.x * s_wide.scale + s_wide.wing;
            s_vertices[i].position.x = pixel * ((float)WIDTH / s_wide.width);
        }
        *vertices = s_vertices;
        return s_count;
    }
    int count = 0;
    for (int i = 0; i < s_count; i += 3) {
        for (int side = 0; side < 2; side++) {
            int n = PC_WidePackTriangle(&s_vertices[i], &s_packedWide[count], MAX_VERTS - count,
                                        s_wide.scale, s_wide.wing, side);
            if (n < 0) return -1;
            count += n;
        }
    }
    *vertices = s_packedWide;
    return count;
}

static int FinishWideTarget(void) {
#ifdef VH_VITA_60FPS
    /* The fixed shader bindings are consumed by the flush. Keep the
     * offscreen target bound until the next pass or final presentation. */
    if (s_gameFastTargets && s_wide.staging) return SDL_RenderFlush(s_renderer);
#endif
    return SDL_SetRenderTarget(s_renderer, NULL);
}

static int RenderWideBatch(ColorSurface *surface, const SDL_Vertex *vertices, int count,
                           int clear, const SceGxmTexture *background) {
    s_wide.gxmError = 0;
    s_wide.submitting = 1;
    int rc = SDL_SetRenderTarget(s_renderer, surface->texture);
    if (!rc) {
        s_gpuIdle = 0;
        s_blendPass.affine = !background;
        s_blendPass.background = background;
        s_blendPass.noSeed = !clear;
        s_blendPass.draws = s_blendPass.result = 0;
        s_blendPass.count = count;
        if (clear) rc = SDL_RenderCopy(s_renderer, s_wide.black, NULL, NULL);
        if (!rc)
            rc = SDL_RenderGeometry(s_renderer, s_atlas, vertices, count, NULL, 0);
        if (FinishWideTarget()) rc = -1;
        s_blendPass.affine = s_blendPass.noSeed = 0;
        s_blendPass.background = NULL;
        if (s_blendPass.draws != (clear ? 2u : 1u) || s_blendPass.result) rc = -1;
    }
    s_wide.submitting = 0;
    return !rc && !s_wide.gxmError;
}

static int SubmitWide(ColorSurface *surface, const SDL_Vertex *vertices, int count) {
    return RenderWideBatch(surface, vertices, count, 1, NULL);
}

static int CopyWidePixels(ColorSurface *target, SDL_Texture *source, const SDL_Rect *rect) {
    s_wide.gxmError = 0;
    s_wide.submitting = 1;
    int rc = SDL_SetRenderTarget(s_renderer, target->texture);
    if (!rc) {
        s_gpuIdle = 0;
        if (SDL_GetRenderTarget(s_renderer) == source) rc = -1;
        else rc = SDL_RenderCopy(s_renderer, source, rect, rect);
        if (FinishWideTarget()) rc = -1;
    }
    s_wide.submitting = 0;
    return !rc && !s_wide.gxmError;
}

static SDL_Rect WideSnapshotBounds(const SDL_Vertex *vertices, int count, int width, int height) {
    float lx = 320, rx = 0, ty = 240, by = 0;
    for (int i = 0; i < count; i++) {
        SDL_FPoint p = vertices[i].position;
        lx = SDL_min(lx, p.x); rx = SDL_max(rx, p.x);
        ty = SDL_min(ty, p.y); by = SDL_max(by, p.y);
    }
    int x = SDL_max(0, (int)SDL_floorf(lx * width / 320) - 1);
    int y = SDL_max(0, (int)SDL_floorf(ty * height / 240) - 1);
    int r = SDL_min(width, (int)SDL_ceilf(rx * width / 320) + 1);
    int b = SDL_min(height, (int)SDL_ceilf(by * height / 240) + 1);
    return (SDL_Rect){x, y, r - x, b - y};
}

static void ResetWideBatch(void) {
    s_count = s_primitiveCount = s_affineQuads = s_directQuads = s_uvSpanQuads = s_blending = 0;
}

static VitaGpuResult FlushWideBatch(void) {
    if (!s_count) return VITA_GPU_OK;
#ifdef VH_VITA_60FPS
    if (s_fps.active && PC_FpsOutOfTime()) return VITA_GPU_STATE;
#endif
    const SDL_Vertex *vertices;
    int count = PrepareWideVertices(&vertices);
    if (count < 0) return VITA_GPU_CAPACITY;
    if (!count) {
        ResetWideBatch();
        return VITA_GPU_OK;
    }
    uint64_t start = s_wide.start ? SDL_GetPerformanceCounter() : 0;
    ColorSurface *target = &s_wide.page[s_wide.pageIndex];
    ColorSurface *snapshot = &s_wide.snapshot;
    int *painted = &s_wide.painted;
    int width = s_wide.width, height = s_wide.height;
#ifdef VH_VITA_60FPS
    if (s_fps.active) {
        target = &s_fps.target;
        snapshot = &s_fps.snapshot;
        painted = &s_fps.painted;
        width = s_fps.width;
        height = s_fps.height;
    }
#endif
    const SceGxmTexture *background = NULL;
    if (s_blending) {
        if (!snapshot->sampler) return VITA_GPU_BLEND_UNAVAILABLE;
        SDL_Rect rect = WideSnapshotBounds(vertices, count, width, height);
        if (rect.w <= 0 || rect.h <= 0) {
            ResetWideBatch();
            return VITA_GPU_OK;
        }
        if (!*painted) {
            if (!CopyWidePixels(target, s_wide.black, NULL)) return VITA_GPU_SUBMIT;
            s_wide.clearBytes += 4u * width * height;
            *painted = 1;
        }
        if (!CopyWidePixels(snapshot, target->texture, &rect)) return VITA_GPU_SUBMIT;
        s_wide.snapshotBytes += 4u * rect.w * rect.h;
        background = snapshot->sampler;
        s_wide.blendScenes++;
    }
    if (!RenderWideBatch(target, vertices, count, !*painted, background)) return VITA_GPU_SUBMIT;
    if (!*painted) s_wide.clearBytes += 4u * width * height;
    *painted = 1;
    s_wide.vertices += count;
    if (start) s_wide.submitTicks += SDL_GetPerformanceCounter() - start;
    ResetWideBatch();
    return VITA_GPU_OK;
}

static VitaGpuResult QueueWideBlend(const RenderCtx *ctx, const RVert v[4],
                                    int r, int g, int b, int textured, int page, int clut, int abr) {
    VitaGpuResult result = PC_VitaGpuBlendQuad(ctx, v, r, g, b, textured, page, clut, abr);
    if ((result == VITA_GPU_BLEND_OVERLAP || result == VITA_GPU_CAPACITY) && s_count) {
        result = FlushWideBatch();
        if (result == VITA_GPU_OK)
            result = PC_VitaGpuBlendQuad(ctx, v, r, g, b, textured, page, clut, abr);
    }
    return result;
}

VitaGpuResult PC_VitaWideQueue(const RenderCtx *ctx, const RVert v[4],
                               int r, int g, int b, int textured, int page, int clut,
                               int semi, int abr, int panorama) {
    VitaGpuResult result;
    if (s_blending && !semi) {
        result = FlushWideBatch();
        if (result != VITA_GPU_OK) return result;
    }
    if (!s_blending) {
        result = panorama ? PC_VitaGpuPanorama(ctx, v, r, g, b, page, clut) :
                           PC_VitaGpuQuad(ctx, v, r, g, b, textured, page, clut, semi, abr);
        int blend = s_wide.effects;
#ifdef VH_VITA_60FPS
        if (s_fps.active) blend = s_fps.snapshot.sampler != NULL;
#endif
        if (!blend || result < VITA_GPU_ABR0 || result > VITA_GPU_ABR3) return result;
        result = FlushWideBatch();
        if (result != VITA_GPU_OK) return result;
    }
    /* Dither is tied to logical PS1 x/y. The packed screen coordinates
     * of the destination sampler cannot represent its phase. */
    if (ctx->dither) return VITA_GPU_DITHER;
    RenderCtx aperture = *ctx;
    aperture.clipX -= 54;
    aperture.clipW += 108;
    result = QueueWideBlend(&aperture, v, r, g, b, textured, page, clut, abr);
    if (result != VITA_GPU_BLEND_FOLDED) return result;
    /* Each triangle of a folded packet sees the destination produced by
     * its predecessor. Never combine them against one snapshot. */
    const RVert first[4] = {v[0], v[1], v[2], v[2]};
    const RVert second[4] = {v[1], v[2], v[3], v[3]};
    result = QueueWideBlend(&aperture, first, r, g, b, textured, page, clut, abr);
    if (result != VITA_GPU_OK && result != VITA_GPU_EMPTY) return result;
    result = FlushWideBatch();
    return result == VITA_GPU_OK ?
        QueueWideBlend(&aperture, second, r, g, b, textured, page, clut, abr) : result;
}

static int CheckWidePixels(void) {
    static const SDL_FPoint quad[6] = {{0,16},{16,16},{0,32},{16,16},{0,32},{16,32}};
    const int start[] = {-36, 152, 342};
    const SDL_Color color[] = {{255,0,0,255}, {0,0,255,255}, {0,255,0,255}};
    s_count = 0;
    for (unsigned q = 0; q < 3; q++)
        for (unsigned i = 0; i < 6; i++)
            s_vertices[s_count++] = (SDL_Vertex){{quad[i].x + start[q], quad[i].y}, color[q],
                                               {0.5f / ATLAS_SIZE, 0.5f / ATLAS_SIZE}};
    const SDL_Vertex *vertices;
    int count = PrepareWideVertices(&vertices);
    int ok = count > 0 && SubmitWide(&s_wide.page[0], vertices, count);
    FinishGpu();
    if (ok) {
        int scale = s_wide.scale, wing = s_wide.wing;
        unsigned squareWidth = 16u * scale;
        const uint32_t *line = s_wide.page[0].pixels + 24 * scale * s_wide.page[0].pitch;
        const unsigned expected[] = {31, 31 << 10, 31 << 5};
        unsigned widths[3] = {0, 0, 0};
        for (int x = 0; x < s_wide.width; ++x)
            for (unsigned q = 0; q < 3; ++q)
                widths[q] += UnpackABGR(line[x]) == expected[q];
        ok = widths[0] == squareWidth && widths[2] == squareWidth &&
             UnpackABGR(line[wing - 28 * scale]) == expected[0] &&
             UnpackABGR(line[wing + (s_wide.packed ? 30 : 350) * scale]) == expected[2] &&
             (s_wide.packed ? widths[1] == 0 : widths[1] == squareWidth &&
              UnpackABGR(line[wing + 160 * scale]) == expected[1]);
    }
    s_count = 0;
    s_wide.scenes = 0;
    PC_LOG("[wide] left/center/right projection pixel self-test=%d\n", ok);
    return ok;
}

static int CheckPanoramaPixels(void) {
    /* The unused atlas border is outside the shelf. Put a transparent
     * guard after a solid repeat and straddle an offset tile boundary. */
    uint32_t strip[WIDE_PANORAMA_PERIOD + 1];
    for (int i = 0; i < WIDE_PANORAMA_PERIOD; i++) strip[i] = PackABGR(0, 0, 31, 255);
    strip[WIDE_PANORAMA_PERIOD] = 0;
    if (SDL_UpdateTexture(s_atlas, &(SDL_Rect){0,1,WIDE_PANORAMA_PERIOD + 1,1}, strip, sizeof(strip)))
        return 0;
    static const unsigned char indices[] = {0,1,2,1,2,3};
    const int boundary = -20;
    int shift = PC_VitaPanoramaUvShift(WIDE_PANORAMA_PERIOD, PC_RASTER_UV_ONE);
    s_count = 0;
    for (int tile = -1; tile <= 0; tile++) {
        for (unsigned i = 0; i < sizeof(indices); i++) {
            int corner = indices[i], right = corner & 1;
            int u = right * WIDE_PANORAMA_PERIOD * PC_RASTER_UV_ONE + PC_RASTER_UV_ONE / 2 - shift;
            s_vertices[s_count++] = (SDL_Vertex){
                {boundary + (tile + right) * WIDE_PANORAMA_PERIOD, 16.5f + 16 * (corner >> 1)},
                {0,0,1,0}, {u / (float)(PC_RASTER_UV_ONE * ATLAS_SIZE), 0.5f / ATLAS_SIZE}
            };
        }
    }
    const SDL_Vertex *vertices;
    int count = PrepareWideVertices(&vertices);
    int ok = count > 0 && SubmitWide(&s_wide.page[0], vertices, count);
    FinishGpu();
    if (ok) {
        unsigned x = s_wide.wing + boundary * s_wide.scale;
        const uint32_t *row = s_wide.page[0].pixels + 24 * s_wide.scale * s_wide.page[0].pitch;
        for (unsigned i = x - 2; i <= x + 2; i++) ok &= UnpackABGR(row[i]) == (31u << 10);
    }
    s_count = 0;
    s_wide.scenes = 0;
    PC_LOG("[wide] panorama repeat boundary pixel self-test=%d scale=%d\n", ok, s_wide.scale);
    return ok;
}

static void WideProbeQuad(int x, int y, int w, int h, SDL_Color color, int u, int v) {
    static const unsigned char indices[] = {0,1,2,1,2,3};
    for (unsigned i = 0; i < sizeof(indices); i++)
        s_vertices[s_count++] = (SDL_Vertex){
            {x + w * (indices[i] & 1), y + h * (indices[i] >> 1)}, color,
            {(u + 0.5f) / ATLAS_SIZE, (v + 0.5f) / ATLAS_SIZE}
        };
}

static int CheckWideEffectPixels(void) {
    ColorSurface *out = &s_wide.page[0];
    uint32_t source[] = {0, PackABGR(12,4,8,255), PackABGR(12,4,8,128)};
    if (SDL_UpdateTexture(s_atlas, &(SDL_Rect){1,2,3,1}, source, sizeof(source))) return 0;
    s_count = 0;
    WideProbeQuad(0,0,320,240,(SDL_Color){Expand(20),Expand(12),Expand(8),255},0,0);
    if (!SubmitWide(out, s_vertices, s_count)) return 0;
    static const unsigned want[] = {
        16 | 8<<5 | 8<<10, 31 | 16<<5 | 16<<10, 8 | 8<<5, 23 | 13<<5 | 10<<10,
        20 | 12<<5 | 8<<10, 12 | 4<<5 | 8<<10, 31 | 16<<5 | 16<<10,
        0, 0x7fff,
    };
    s_count = 0;
    for (int abr = 0; abr < 4; abr++)
        WideProbeQuad(32 + abr * 32,32,16,16,(SDL_Color){Expand(12),Expand(4),Expand(8),4+abr},0,0);
    for (int i = 0; i < 3; i++)
        WideProbeQuad(160 + i * 32,32,16,16,(SDL_Color){255,255,255,1},i+1,2);
    WideProbeQuad(256,32,16,16,(SDL_Color){255,255,255,6},0,0);
    WideProbeQuad(288,32,16,16,(SDL_Color){255,255,255,5},0,0);
    SDL_Rect patch = WideSnapshotBounds(s_vertices, s_count, s_wide.width, s_wide.height);
    int ok = CopyWidePixels(&s_wide.snapshot, out->texture, &patch) &&
             RenderWideBatch(out, s_vertices, s_count, 0, s_wide.snapshot.sampler);
    FinishGpu();
    if (ok) {
        const uint32_t *row = out->pixels + (40 * s_wide.height / 240) * out->pitch;
        for (unsigned i = 0; i < sizeof(want)/sizeof(*want); i++)
            ok &= (UnpackABGR(row[(40 + i * 32) * s_wide.width / 320]) & 0x7fff) == want[i];
        ok &= UnpackABGR(row[0]) == (20 | 12<<5 | 8<<10);
    }
    if (ok) {
        s_count = 0;
        WideProbeQuad(32,32,16,16,(SDL_Color){Expand(1),0,0,5},0,0);
        patch = WideSnapshotBounds(s_vertices, s_count, s_wide.width, s_wide.height);
        ok = CopyWidePixels(&s_wide.snapshot, out->texture, &patch) &&
             RenderWideBatch(out, s_vertices, s_count, 0, s_wide.snapshot.sampler);
        FinishGpu();
        const uint32_t *row = out->pixels + (40 * s_wide.height / 240) * out->pitch;
        ok &= (UnpackABGR(row[40 * s_wide.width / 320]) & 0x7fff) == (17 | 8<<5 | 8<<10);
        ok &= UnpackABGR(row[0]) == (20 | 12<<5 | 8<<10);
    }
    s_count = 0;
    s_wide.scenes = 0;
    return ok;
}

static void ReleaseWideTargets(void) {
    PC_VitaGpuPrepareDisplay();
    FinishGpu();
    for (unsigned i = 0; i < 2; ++i) {
        if (s_wide.page[i].texture) SDL_DestroyTexture(s_wide.page[i].texture);
        s_wide.page[i] = (ColorSurface){0};
    }
}

static void StartWide(void) {
    if (!s_wide.requested) {
        PC_LOG("[wide] requested=4:3 effective=4:3 target=%dx%d reason=configuration\n",
               WIDTH * PC_VitaGpuActiveScale(), HEIGHT * PC_VitaGpuActiveScale());
        return;
    }
    const char *layout = getenv("VH_WIDE_LAYOUT");
    const char *scale = getenv("VH_WIDE_SCALE");
    s_wide.packed = !layout || strcmp(layout, "full");
    s_wide.scale = scale && !strcmp(scale, "1") ? 1 : 2;
    s_wide.wing = PC_VitaWideWingPixels(s_wide.scale);
    s_wide.height = HEIGHT * s_wide.scale;
    if ((s_wide.scale == 2 && !s_hiresEnabled) || !s_affineEnabled) {
        WideUnavailable(!s_affineEnabled ? "requires affine shader" : "854x480 requires 2x GXM", 0);
        return;
    }
    if (getenv("VH_GPU_REPLAY") || getenv("VH_GPU_RECORD")) {
        WideUnavailable("capture and replay use native fixtures", 0);
        return;
    }
    const char *failure = "wide target or seed allocation failed";
    const SceGxmTexture *unused;
    const uint32_t black = PackABGR(0, 0, 0, 255);
    s_wide.black = MakeTexture(SDL_TEXTUREACCESS_STREAMING, 1, 1, SDL_BLENDMODE_NONE, &unused);
    if (!s_wide.black || SDL_UpdateTexture(s_wide.black, NULL, &black, sizeof(black))) goto fail;
    for (;;) {
        s_wide.width = 2 * s_wide.wing + (s_wide.packed ? 0 : WIDTH * s_wide.scale);
        if (MakeDrawTarget(&s_wide.page[0], s_wide.width, s_wide.height) &&
            MakeDrawTarget(&s_wide.page[1], s_wide.width, s_wide.height)) {
            if (PC_VitaGpuPrepareDisplay() && CheckWidePixels()) {
                if (s_panoramaFix && !CheckPanoramaPixels()) {
                    s_panoramaFix = 0;
                    PC_LOG("[wide] panorama phase test failed, using legacy sampling\n");
                }
                if (PC_VitaGpuPrepareDisplay()) break;
            }
            failure = "wide projection pixel test failed";
        } else {
            failure = "wide target allocation failed";
        }
        if (!s_wide.packed) goto fail;
        PC_LOG("[wide] packed target unavailable, retrying full layout (%s)\n", failure);
        ReleaseWideTargets();
        s_wide.packed = 0;
    }
    if (PC_WideEffectsEnabled()) {
        s_wide.effects = s_blendEnabled && MakeDrawTarget(&s_wide.snapshot, s_wide.width, s_wide.height) &&
                         s_wide.snapshot.sampler && CheckWideEffectPixels();
        PC_LOG("[wide] ordered wing blend pixel self-test=%d\n", s_wide.effects);
        if (!s_wide.effects && s_wide.snapshot.texture) {
            PC_VitaGpuPrepareDisplay();
            FinishGpu();
            SDL_DestroyTexture(s_wide.snapshot.texture);
            s_wide.snapshot = (ColorSurface){0};
        }
    }
    s_wide.enabled = 1;
    PC_LOG("[wide] available=%dx%d layout=%s target=%dx%d pages=2 mappedColorBytes=%u nativeAuthority=1024x512\n",
           WIDTH * s_wide.scale + 2 * s_wide.wing, s_wide.height, s_wide.packed ? "packed" : "full",
           s_wide.width, s_wide.height, 4u * s_wide.height * (s_wide.page[0].pitch + s_wide.page[1].pitch));
    return;
fail:
    ReleaseWideTargets();
    if (s_wide.black) SDL_DestroyTexture(s_wide.black);
    s_wide.black = NULL;
    WideUnavailable(failure, 1);
}

void PC_VitaWideFrame(const RECT *clip) {
    PcWideFrame frame = PC_WideTakeFrame();
    s_wide.drawing = g_pcProfile != 0;
    if (!s_wide.enabled) {
        if (s_wide.unavailableFailed) WideFailed(s_wide.unavailable);
        else if (s_wide.unavailable) WideAspect(0, s_wide.unavailable);
        return;
    }
    s_wide.overlayActive = s_wide.overlayFailed = 0;
    s_wide.overlayReason = "waiting for the paired wide draw page";
    const DrawSurface *surface = FindSurface(clip);
    const char *blocked = frame.reason;
    unsigned scope = frame.scope;
    if (!surface) blocked = "draw area is not a native battle page";
    else if (PC_OverlayIsOpen()) blocked = "options overlay";
    else if (s_wide.scale == 2 && !s_hiresEnabled) blocked = "2x GXM unavailable";
    else if (TrcRecording() || TrcReplaying()) blocked = "trace capture or replay";
    if (blocked) scope = 0;
    if (scope != s_wide.scope) {
        s_wide.valid[0] = s_wide.valid[1] = 0;
        s_wide.pageReason[0] = s_wide.pageReason[1] = "awaiting a wide draw in this scene";
        s_wide.pageFailed[0] = s_wide.pageFailed[1] = 0;
    }
    s_wide.scope = scope;
    if (!scope) {
        WideAspect(0, blocked);
        return;
    }
    unsigned page = surface - s_surfaces;
    s_wide.valid[page] = 0;
    s_wide.pageDense[page] = 0;
    s_wide.pageScene[page] = frame.scene;
    s_wide.pageReason[page] = "native GXM ordering table unfinished";
    s_wide.pageFailed[page] = 1;
}

void PC_VitaWideNativeFallback(const RECT *clip, VitaGpuResult result) {
    DrawSurface *surface = FindSurface(clip);
    if (!s_wide.scope || !surface) return;
    unsigned page = surface - s_surfaces;
    s_wide.pageReason[page] = result == VITA_GPU_PACKET ? "native OT contains an unsupported packet" :
        result == VITA_GPU_CAPACITY ? "native OT command buffer full" :
        result == VITA_GPU_STATE ? "native GXM draw state is incompatible" :
        result == VITA_GPU_SUBMIT ? "native GXM submission failed" :
        "native ordering table used software fallback";
    s_wide.pageFailed[page] = 1;
    WideFailed(s_wide.pageReason[page]);
}

int PC_VitaWideBegin(const RECT *clip) {
    if (!s_wide.scope) return 0;
    s_draw = FindSurface(clip);
    if (!s_draw) return 0;
    s_wide.pageIndex = s_draw - s_surfaces;
    int missingCenter = s_wide.scale == 2 ? !s_draw->hires.valid : !s_draw->valid;
    if (missingCenter || !s_affineEnabled || !s_atlas) {
        s_wide.centerBlocked += missingCenter;
        s_wide.pageReason[s_wide.pageIndex] = missingCenter ? "draw page has no compatible center" :
            !s_affineEnabled ? "affine shader unavailable" : "texture atlas unavailable";
        return 0;
    }
    s_wide.staging = 1;
    s_wide.attempts++;
    s_wide.start = g_pcProfile ? SDL_GetPerformanceCounter() : 0;
    s_wide.profileStart = PC_PROFILE_START();
    s_wide.uploadsAtStart = tick.atlasBytes;
    s_wide.waitsAtStart = tick.waits;
    s_wide.atlasReason = NULL;
    if (s_atlasNeedsReset) RetireAtlasShelf();
    s_wide.painted = 0;
    ResetWideBatch();
    return 1;
}

int PC_VitaWideRetry(void) {
    if (!s_atlasNeedsReset) return 0;
    /* Retire all queued readers, discard any partial frame and clear the page
     * at the first batch of the ordered retry. The native page is untouched. */
    ResetWideBatch();
    RetireAtlasShelf();
    s_wide.painted = 0;
    s_wide.atlasReason = NULL;
    s_cache.wideRetries++;
    return 1;
}

void PC_VitaWideEnd(VitaGpuResult result) {
    int page = s_wide.pageIndex;
    if (result == VITA_GPU_OK) result = FlushWideBatch();
    s_wide.staging = 0;
    if (result != VITA_GPU_OK) {
        s_wide.rejects++;
        s_wide.lastFailure = result;
        s_wide.pageReason[page] = result == VITA_GPU_ATLAS && s_wide.atlasReason ?
                                 s_wide.atlasReason : WideGpuReason(result);
    } else if (!s_wide.painted) {
        s_wide.pageReason[page] = "no additional world geometry";
        s_wide.pageFailed[page] = 0;
    } else {
        s_wide.valid[page] = s_wide.scope;
        s_wide.frames++;
    }
    if (result == VITA_GPU_SUBMIT) {
        PC_VitaGpuPrepareDisplay();
        if (s_wide.effects) s_wide.effects = 0;
        else WideUnavailable("wide GXM submission failed", 1);
    }
    if (s_wide.start) {
        uint64_t end = SDL_GetPerformanceCounter();
        s_wide.workTicks += end - s_wide.start;
    }
    s_wide.uploadBytes += tick.atlasBytes - s_wide.uploadsAtStart;
    s_wide.waits += tick.waits - s_wide.waitsAtStart;
    PC_PROFILE_END(PCP_GXM_WIDE, s_wide.profileStart);
}

static int ComposeWide(SDL_Texture *wing, SDL_Texture *center, const SDL_Rect *centerSrc,
                       const SDL_Rect *leftSrc, const SDL_Rect *rightSrc) {
    const SDL_Rect left = {0, WIDE_DST_Y, WIDE_DST_WING, WIDE_DST_H};
    const SDL_Rect middle = {WIDE_DST_WING, WIDE_DST_Y, WIDE_DST_CENTER, WIDE_DST_H};
    const SDL_Rect right = {WIDE_PANEL_W - WIDE_DST_WING, WIDE_DST_Y, WIDE_DST_WING, WIDE_DST_H};
    return !SDL_RenderCopy(s_renderer, wing, leftSrc, &left) &&
           !SDL_RenderCopy(s_renderer, center, centerSrc, &middle) &&
           !SDL_RenderCopy(s_renderer, wing, rightSrc, &right);
}

static int PresentWide(const DrawSurface *surface, SDL_Texture *center) {
    unsigned page = surface - s_surfaces;
    if (!s_wide.scope) return 0;
    int missingCenter = s_wide.scale == 2 ? !s_hiresEnabled || !surface->hires.valid : !surface->valid;
    if (missingCenter || s_wide.valid[page] != s_wide.scope) {
        const char *reason = missingCenter ? "compatible center unavailable" : s_wide.pageReason[page];
        if (missingCenter || s_wide.pageFailed[page])
            WideFailed(reason);
        else
            WideAspect(0, reason);
        return 0;
    }
    if (s_wide.scale == 1) {
        center = surface->buffers[surface->front].texture;
    }
    SDL_Texture *wing = s_wide.page[page].texture;
    const SDL_Rect leftSrc = {0,0,s_wide.wing,s_wide.height};
    const SDL_Rect rightSrc = {s_wide.wing + (s_wide.packed ? 0 : WIDTH * s_wide.scale),0,s_wide.wing,s_wide.height};
    if (!ComposeWide(wing, center, NULL, &leftSrc, &rightSrc)) {
        WideFailed("wide display copy failed");
        return -1;
    }
    s_wide.shown++;
    s_wide.denseShown += s_wide.pageDense[page];
    s_wide.sampledBytes += 8u * s_wide.wing * s_wide.height;
    WideAspect(1, s_wide.pageScene[page] ? s_wide.pageScene[page] : "3D field");
    return 1;
}
#endif

#ifdef VH_VITA_60FPS
static void StartFps(void) {
    s_fps.frequency = SDL_GetPerformanceFrequency();
    s_fps.scale = PC_VitaGpuActiveScale();
    if (g_pcTargetFps != 60 || !s_affineEnabled || TrcRecording() || TrcReplaying()) return;
    if (s_wide.enabled && s_wide.scale != s_fps.scale) {
        if (s_fps.diag) PC_LOG("[fps-experiment] midpoint unavailable: center and wing scales differ\n");
        return;
    }
    s_fps.wing = s_wide.enabled ? PC_VitaWideWingPixels(s_fps.scale) : 0;
    s_fps.width = WIDTH * s_fps.scale + 2 * s_fps.wing;
    s_fps.height = HEIGHT * s_fps.scale;
    if (!s_wide.black) {
        const SceGxmTexture *unused;
        const uint32_t black = PackABGR(0, 0, 0, 255);
        s_wide.black = MakeTexture(SDL_TEXTUREACCESS_STREAMING, 1, 1, SDL_BLENDMODE_NONE, &unused);
        if (!s_wide.black || SDL_UpdateTexture(s_wide.black, NULL, &black, sizeof(black))) return;
    }
    if (!MakeDrawTarget(&s_fps.target, s_fps.width, s_fps.height)) {
        if (s_fps.diag) PC_LOG("[fps-experiment] midpoint target allocation failed\n");
        return;
    }
    if (s_wide.effects || (!s_wide.enabled && s_blendEnabled))
        MakeDrawTarget(&s_fps.snapshot, s_fps.width, s_fps.height);
    if (s_fps.diag) PC_LOG("[fps-experiment] midpoint target=%dx%d blend=%d\n",
                          s_fps.width, s_fps.height, s_fps.snapshot.sampler != NULL);
}

void PC_FpsEngineTick(const PcFpsCamera *camera, int nextY, unsigned scope,
                      unsigned category, const char *blocked) {
    if (s_fps.diag && blocked && blocked != s_fps.blocked)
        PC_LOG("[fps-scene] rejected: %s\n", blocked);
    s_fps.camera = *camera;
    s_fps.nextY = nextY;
    s_fps.scope = scope;
    s_fps.category = category;
    s_fps.blocked = blocked;
    s_fps.armed = 1;
    s_fps.ticks++;
}

void PC_FpsCaptureDraw(const RECT *clip, int count) {
    DrawSurface *surface = FindSurface(clip);
    if ((!s_fps.diag && g_pcTargetFps != 60) || !surface) return;
    int page = surface - s_surfaces;
    s_fps.drawPage = page;
    int capture = s_fps.capture && PC_FpsCanCapture();
    if (capture || s_fps.diag) s_fps.signature[page] = PC_FpsSaveCommands(page, count, capture);
    if (!capture) {
        s_fps.page[page].generation = 0;
        return;
    }
    s_fps.page[page] = (FpsDraw){.camera = s_fps.camera, .scope = s_fps.scope,
        .generation = s_fps.generation, .atlasVersion = s_fpsAtlasVersion, .category = s_fps.category};
}

static double FpsNow(void) {
    return s_fps.clockTicksMs + 1000.0 * (SDL_GetPerformanceCounter() - s_fps.clockOrigin) / s_fps.frequency;
}

int PC_FpsOutOfTime(void) {
    if (FpsNow() < s_fps.workDeadline) return 0;
    s_fps.timedOut = 1;
    return 1;
}

VitaGpuResult PC_FpsQueue(const RenderCtx *ctx, const RVert v[4], const RVert original[4],
                         int r, int g, int b, int textured, int page, int clut,
                         int semi, int abr, int panorama, int portrait, int clipCenter) {
    VitaGpuResult result = VITA_GPU_OK;
    if (clipCenter || (portrait && s_blending)) result = FlushWideBatch();
    if (result != VITA_GPU_OK) return result;
    s_fps.originalVerts = original;
    s_fps.clipCenter = clipCenter;
    if (portrait && textured && !semi)
        result = PC_VitaGpuPortrait(ctx, v, r, g, b, page, clut);
    else
        result = PC_VitaWideQueue(ctx, v, r, g, b, textured, page, clut, semi, abr, panorama);
    s_fps.originalVerts = NULL;
    if (clipCenter && (result == VITA_GPU_OK || result == VITA_GPU_EMPTY)) {
        VitaGpuResult flush = FlushWideBatch();
        if (flush != VITA_GPU_OK) result = flush;
    }
    s_fps.clipCenter = 0;
    return result;
}

static void FpsPresentTime(void) {
    Uint64 now = SDL_GetPerformanceCounter();
    if (s_fps.lastPresent) {
        Uint64 gap = now - s_fps.lastPresent;
        s_fps.gapSum += gap;
        if (s_fps.gapMax < gap) s_fps.gapMax = gap;
        s_fps.gapCount++;
        unsigned ms = gap * 1000 / s_fps.frequency;
        s_fps.gapBins[ms < 14 ? 0 : ms < 20 ? 1 : ms < 36 ? 2 : 3]++;
    }
    s_fps.lastPresent = now;
}

void PC_FpsNoteLimiter(unsigned elapsedMs) {
    s_fps.limiterMs += elapsedMs;
}

#ifdef VH_VITA_RC1
void PC_FpsResetPresentation(void) {
    s_fps.armed = s_fps.capture = 0;
    s_fps.page[0].generation = s_fps.page[1].generation = 0;
    s_fps.shownPage = -1;
    s_fps.lastOriginalMs = s_fps.phase = 0;
    s_fps.lastPresent = 0;
}
#endif

static void FpsReport(void) {
    if (!s_fps.diag || !s_fps.frequency) return;
    Uint64 now = SDL_GetPerformanceCounter(), hz = s_fps.frequency;
    if (!s_fps.reportStart) {
        s_fps.reportStart = now;
#ifdef VH_VITA_RC2
        PC_LOG("[fps-runtime] cadence reporting active gpu=%d scale=%d\n", s_enabled, PC_VitaGpuActiveScale());
#endif
    }
    Uint64 elapsed = now - s_fps.reportStart;
    if (elapsed < 4 * hz) return;
    double perSecond = (double)hz / elapsed, ms = 1000.0 / hz;
    PC_LOG("[fps-experiment] uniqueFPS=%.2f original=%u midGenerated=%u midPresented=%u "
           "duplicate=%u simHz=%.2f eligible=%u scene=%u unpaired=%u camera=%u deadline=%u overrun=%u "
           "gapMsAvg=%.2f gapMsMax=%.2f midWorkMsMax=%.2f\n",
           perSecond * (s_fps.originals + s_fps.presented), s_fps.originals, s_fps.generated,
           s_fps.presented, s_fps.duplicates, perSecond * s_fps.ticks, s_fps.eligible,
           s_fps.ineligible, s_fps.unpaired, s_fps.cameraReject, s_fps.deadlineReject, s_fps.overruns,
           s_fps.gapCount ? ms * s_fps.gapSum / s_fps.gapCount : 0.0, ms * s_fps.gapMax,
           ms * s_fps.workMax);
    for (int i = 1; i < VITA_GPU_REASON_COUNT; ++i) {
        if (!s_fps.rejects[i]) continue;
        const char *reason = WideGpuReason(i);
        if (i == VITA_GPU_ATLAS) reason = "texture unavailable within atlas budget";
        if (i == VITA_GPU_STATE) reason = "unsupported camera projection";
        if (i == VITA_GPU_EMPTY) reason = "no distinct visible motion";
        if (i == VITA_GPU_FPS_BACKDROP) reason = "no safely reconstructable backing layer";
        if (i == VITA_GPU_PACKET) reason = "unsupported midpoint packet";
        if (i == VITA_GPU_BLEND_SHAPE) reason = "unsupported midpoint blend shape";
        PC_LOG("[fps-reject] %s count=%u\n", reason, s_fps.rejects[i]);
    }
    if (s_fps.presented || s_fps.atlasReused || s_fps.atlasRefill) {
        const unsigned *f = s_fps.features;
        PC_LOG("[fps-coverage] terrain=%u cursor=%u unit=%u celMotion=%u effect=%u ui=%u "
               "dialogue=%u cutscene=%u combat=%u transform=%u blend=%u camera=%u atlasHistory=%u atlasRefill=%u\n",
               f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11],
               s_fps.atlasReused, s_fps.atlasRefill);
    }
    unsigned flip[4];
    for (unsigned i = 0; i < SDL_arraysize(flip); ++i)
        flip[i] = __atomic_exchange_n(&s_fpsFlipGaps[i], 0, __ATOMIC_RELAXED);
    PC_LOG("[fps-budget] target=%dx%d nativeUs=%llu/%u prepareUs=%llu stageUs=%llu submitUs=%llu "
           "queueUs=%llu/%u limiterMs=%u midSleepUs=%llu gpuFinishUs=%llu workerBusy=%u "
           "phase=%u work=%u submit=%u adaptive=%u presentGapBins=%u/%u/%u/%u "
           "queueVblankGaps=%u/%u/%u/%u flipVblankGaps=%u/%u/%u/%u cpuMHz=%d gpuMHz=%d\n",
           s_fps.width ? s_fps.width : WIDTH * s_fps.scale + (s_wide.enabled ? 2 * s_wide.wing : 0),
           s_fps.height ? s_fps.height : HEIGHT * s_fps.scale, s_fps.nativeUs, s_fps.nativeFrames,
           s_fps.prepUs, s_fps.stageUs, s_fps.submitUs, s_fps.queueUs, s_fps.queueCount,
           s_fps.limiterMs, s_fps.idleUs, s_fps.syncUs,
           s_fps.workerMiss, s_fps.phaseMiss, s_fps.workMiss, s_fps.submitMiss, s_fps.adaptiveSkip,
           s_fps.gapBins[0], s_fps.gapBins[1], s_fps.gapBins[2], s_fps.gapBins[3],
           s_fps.queueGap[0], s_fps.queueGap[1], s_fps.queueGap[2], s_fps.queueGap[3],
           flip[0], flip[1], flip[2], flip[3], scePowerGetArmClockFrequency(), scePowerGetGpuClockFrequency());
    s_fps.nativeUs = s_fps.prepUs = s_fps.stageUs = s_fps.submitUs = s_fps.queueUs = s_fps.idleUs = s_fps.syncUs = 0;
    s_fps.limiterMs = 0;
    s_fps.workerMiss = s_fps.phaseMiss = s_fps.workMiss = s_fps.submitMiss = s_fps.adaptiveSkip = 0;
    s_fps.nativeFrames = s_fps.queueCount = 0;
    memset(s_fps.gapBins, 0, sizeof(s_fps.gapBins));
    memset(s_fps.queueGap, 0, sizeof(s_fps.queueGap));
    s_fps.atlasReused = s_fps.atlasRefill = 0;
    memset(s_fps.features, 0, sizeof(s_fps.features));
    s_fps.reportStart = now;
    s_fps.gapSum = s_fps.gapMax = s_fps.workMax = 0;
    s_fps.gapCount = s_fps.originals = s_fps.generated = s_fps.presented = s_fps.duplicates = 0;
    s_fps.ticks = s_fps.eligible = s_fps.ineligible = s_fps.unpaired = s_fps.cameraReject = 0;
    s_fps.deadlineReject = s_fps.overruns = 0;
    memset(s_fps.rejects, 0, sizeof(s_fps.rejects));
}

static int FpsCenterReady(int page) {
    return s_fps.scale == 2 ? s_hiresEnabled && s_surfaces[page].hires.valid : s_surfaces[page].valid;
}

static int FpsPair(int older, int newer) {
    if (older < 0 || newer < 0 || older == newer || s_fps.scale != PC_VitaGpuActiveScale() ||
        !FpsCenterReady(older) || !FpsCenterReady(newer)) return 0;
    const FpsDraw *a = &s_fps.page[older], *b = &s_fps.page[newer];
    return a->generation && a->generation + 1 == b->generation &&
           b->generation == s_fps.generation && a->generation == s_fps.pageDraw[older] &&
           b->generation == s_fps.pageDraw[newer] && a->scope == b->scope && a->wide == b->wide;
}

static void FpsKick(int newer) {
    int older = newer ^ 1;
    if (s_fps.suspended || s_fps.cooldown || !FpsPair(older, newer) ||
        s_fps.signature[older] == s_fps.signature[newer]) return;
    const PcFpsCamera *a = &s_fps.page[older].camera, *b = &s_fps.page[newer].camera;
    PcFpsProjection projection;
    int camera = s_fps.page[older].category & PC_FPS_SCREEN_SPACE ? 2 :
                 PC_FpsProjection(a, b, &projection);
    PC_FpsPrepareAsync(older, newer, s_fps.generation, camera == 1 ? &projection : NULL,
                       camera ? PC_FpsAngleDelta(a->yaw, b->yaw) : 0,
                       camera ? PC_FpsAngleDelta(a->pitch, b->pitch) : 0, s_fps.page[older].wide);
}

static void FpsCooldown(void) {
    s_fps.overruns++;
    s_fps.cooldown = 4;
}

void PC_FpsWaitForOriginalTick(double deadline, double vblankMs, int eligible) {
    FpsReport();
    if (g_pcTargetFps != 60) return;
    s_fps.capture = s_fps.armed && s_fps.scope && eligible && s_fps.target.texture &&
                    !s_fps.disabled && !PC_OverlayIsOpen() && !TrcRecording() && !TrcReplaying();
    if (s_fps.armed && !s_fps.capture) s_fps.ineligible++;
    s_fps.armed = 0;
    if (!s_fps.capture) {
        s_fps.page[0].generation = s_fps.page[1].generation = 0;
        return;
    }
    s_fps.eligible++;
    if (s_fps.suspended) {
        s_fps.adaptiveSkip++;
        s_fps.capture = 0;
        return;
    }

    const RECT nextRect = {0, s_fps.nextY, WIDTH, HEIGHT};
    const DrawSurface *next = FindSurface(&nextRect);
    int older = s_fps.shownPage;
    int newer = next ? next - s_surfaces : -1;
    if (!s_affineEnabled || !FpsPair(older, newer) ||
        s_fps.page[older].scope != s_fps.scope || s_fps.page[older].wide != s_fps.shownWide ||
        s_fps.page[older].generation != s_fps.seen[older]) {
        s_fps.unpaired++;
        return;
    }
    if (s_fps.signature[older] == s_fps.signature[newer]) {
        s_fps.rejects[VITA_GPU_EMPTY]++;
        return;
    }

    /* The nominal tick deadline defines the slot. Actual present times
     * only steer a bounded phase estimate and reject too-short gaps. */
    s_fps.clockTicksMs = SDL_GetTicks();
    s_fps.clockOrigin = SDL_GetPerformanceCounter();
    double middle = PC_FpsSlot(deadline, vblankMs, s_fps.lastOriginalMs, &s_fps.phase);
    s_fps.workCost *= 0.96;
    s_fps.presentCost *= 0.92;
    double submitBy = PC_FpsSubmitBy(middle, deadline, SDL_min(5.0, s_fps.presentCost));
    if (s_fps.cooldown || middle > submitBy || middle < s_fps.lastOriginalMs + 11.0) {
        if (s_fps.cooldown) s_fps.cooldown--;
        s_fps.phaseMiss++;
        s_fps.deadlineReject++;
        return;
    }
    s_fps.workDeadline = SDL_min(middle + 1.5, submitBy - 0.75);
    if (FpsNow() + SDL_max(1.0, s_fps.workCost) > s_fps.workDeadline) {
        s_fps.workMiss++;
        s_fps.deadlineReject++;
        return;
    }

    const PcFpsCamera *a = &s_fps.page[older].camera, *b = &s_fps.page[newer].camera;
    PcFpsProjection projection;
    int camera = s_fps.page[older].category & PC_FPS_SCREEN_SPACE ? 2 :
                 PC_FpsProjection(a, b, &projection);
    if (!camera) s_fps.cameraReject++;
    s_fps.timedOut = 0;
    unsigned motion = 0, prepUs = 0;
    VitaGpuResult result;
    if (!PC_FpsReady(older, newer, s_fps.generation, camera == 1 ? &projection : NULL,
                     camera ? PC_FpsAngleDelta(a->yaw, b->yaw) : 0,
                     camera ? PC_FpsAngleDelta(a->pitch, b->pitch) : 0,
                     s_fps.shownWide, &result, &motion, &prepUs)) {
        s_fps.workerMiss++;
        return;
    }
    s_fps.prepUs += prepUs;
    if (s_fps.timedOut) {
        s_fps.workMiss++;
        s_fps.deadlineReject++;
        return;
    }
    if (result != VITA_GPU_OK) {
        s_fps.rejects[result]++;
        return;
    }

    Uint64 start = SDL_GetPerformanceCounter();
    DrawSurface *savedDraw = s_draw;
    s_draw = &s_surfaces[older];
    s_fps.active = s_wide.staging = 1;
    s_fps.painted = 0;
    s_fps.replayVersion = s_fps.page[older].atlasVersion;
    s_fps.uploadPixels = 0;
    ResetWideBatch();
    result = PC_FpsStagePrepared();
    if (result == VITA_GPU_OK) result = FlushWideBatch();
    ResetWideBatch();
    s_fps.active = s_wide.staging = 0;
    s_draw = savedDraw;
    if (!PC_VitaGpuPrepareDisplay()) result = VITA_GPU_SUBMIT;
    Uint64 work = SDL_GetPerformanceCounter() - start;
    s_fps.stageUs += work * 1000000 / s_fps.frequency;
    if (work > s_fps.workMax) s_fps.workMax = work;
    double workMs = 1000.0 * work / s_fps.frequency;
    if (result == VITA_GPU_OK || s_fps.timedOut)
        s_fps.workCost = SDL_max(SDL_min(9.0, workMs), s_fps.workCost * 0.8);
    if (FpsNow() >= deadline) {
        FpsCooldown();
        return;
    }
    if (s_fps.timedOut) {
        s_fps.workMiss++;
        s_fps.deadlineReject++;
        return;
    }
    if (result != VITA_GPU_OK || !s_fps.painted) {
        s_fps.rejects[result == VITA_GPU_OK ? VITA_GPU_EMPTY : result]++;
        if (result == VITA_GPU_SUBMIT) {
            s_fps.disabled = 1;
            PC_LOG("[fps-experiment] midpoint submission failed: %s\n", SDL_GetError());
        }
        return;
    }
    s_fps.generated++;
    s_fps.workDeadline = submitBy;

    int width = WIDTH * s_fps.scale;
    const SDL_Rect left = {0, 0, s_fps.wing, s_fps.height};
    const SDL_Rect center = {s_fps.wing, 0, width, s_fps.height};
    const SDL_Rect right = {s_fps.wing + width, 0, s_fps.wing, s_fps.height};
    const SDL_Rect nativeDst = {117, 0, 725, 544};
    SDL_Texture *texture = s_fps.target.texture;
    SDL_SetRenderDrawColor(s_renderer, 0, 0, 0, 255);
    if (SDL_RenderClear(s_renderer) ||
        (s_fps.shownWide ? !ComposeWide(texture, texture, &center, &left, &right) :
                          SDL_RenderCopy(s_renderer, texture, &center, &nativeDst))) {
        s_fps.rejects[VITA_GPU_SUBMIT]++;
        return;
    }
    double now = FpsNow();
    if (now + 0.20 < middle) {
        unsigned sleepUs = (unsigned)((middle - now - 0.15) * 1000.0);
        Uint64 sleep = sceKernelGetProcessTimeWide();
        sceKernelDelayThread(sleepUs);
        s_fps.idleUs += sceKernelGetProcessTimeWide() - sleep;
    }
    if (PC_FpsOutOfTime()) {
        s_fps.submitMiss++;
        s_fps.deadlineReject++;
        return;
    }
    Uint64 submit = sceKernelGetProcessTimeWide();
    s_gpuIdle = 0;
#ifdef VH_VITA_RC2
    { extern void PC_DrawBattleSpeedBadge(void); PC_DrawBattleSpeedBadge(); }
#endif
    SDL_RenderPresent(s_renderer);
    Uint64 us = sceKernelGetProcessTimeWide() - submit;
    s_fps.submitUs += us;
    s_fps.presentCost = SDL_max(us * 0.001, s_fps.presentCost * 0.85);
    s_fps.presented++;
    unsigned coverage = motion | s_fps.page[older].category | s_fps.page[newer].category;
    if (camera == 1 && (motion & PC_FPS_TERRAIN)) coverage |= PC_FPS_CAMERA;
    for (unsigned i = 0; i < SDL_arraysize(s_fps.features); ++i)
        s_fps.features[i] += (coverage >> i) & 1u;
    if (s_fps.diag) FpsPresentTime();
    if (FpsNow() >= deadline) FpsCooldown();
}
#endif

int PC_VitaGpuPresent(const RECT *rect) {
    DrawSurface *surface = FindSurface(rect);
    PcProfileTime timer;
#ifdef VH_VITA_WIDESCREEN
    if (s_wide.enabled && !surface) PC_VitaWidePresentBlocked("display area is not a native battle page");
#endif
    if (!s_enabled || !surface) return 0;
    SDL_Texture *texture = NULL;
#ifdef VH_VITA_HIRES_FAST
    if (s_hiresEnabled && surface->hires.valid) {
        RefreshHiRes(surface);
        texture = surface->hires.buffers[surface->hires.front].texture;
    }
#endif
    if (!texture && surface->valid) texture = surface->buffers[surface->front].texture;
    if (!texture) {
#ifdef VH_VITA_WIDESCREEN
        if (s_wide.scope) WideFailed("native GXM display page unavailable");
#endif
        return 0;
    }
    timer = PC_PROFILE_START();
    s_gpuIdle = 0;
    const SDL_Rect dst = {117, 0, 725, 544};
    SDL_SetRenderDrawColor(s_renderer, 0, 0, 0, 255);
    if (SDL_RenderClear(s_renderer))
        return 0;
#ifdef VH_VITA_WIDESCREEN
    int wide = PresentWide(surface, texture);
    if (wide <= 0) {
        if (wide < 0 && SDL_RenderClear(s_renderer)) return 0;
        if (SDL_RenderCopy(s_renderer, texture, NULL, &dst)) return 0;
    }
#else
    if (SDL_RenderCopy(s_renderer, texture, NULL, &dst)) return 0;
#endif
    PC_PROFILE_END(PCP_GXM_COMPOSE, timer);
#ifdef VH_VITA_DIAGNOSTICS
    extern void PC_GpuDrawSlowOverlay(SDL_Renderer *renderer);
    PC_GpuDrawSlowOverlay(s_renderer);
#endif
#ifdef VH_VITA_RC1
    extern void PC_DrawBattleSpeedBadge(void);
    PC_DrawBattleSpeedBadge();
#endif
    SDL_RenderPresent(s_renderer);
#ifdef VH_VITA_60FPS
    if (g_pcTargetFps == 60 || s_fps.diag) {
        int page = surface - s_surfaces;
        unsigned generation = s_fps.pageDraw[page];
        s_fps.shownPage = page;
        s_fps.shownWide = wide > 0;
        s_fps.lastOriginalMs = SDL_GetTicks();
        if (generation) {
            unsigned signature = s_fps.signature[page];
            if (generation == s_fps.seen[page] ||
                (s_fps.signatureValid && signature == s_fps.lastSignature)) s_fps.duplicates++;
            else s_fps.originals++;
            s_fps.seen[page] = generation;
            s_fps.lastSignature = signature;
            s_fps.signatureValid = 1;
        }
        if (s_fps.diag) FpsPresentTime();
    }
#endif
#ifdef VH_SPU_ASYNC
    PC_MulticorePresented();
#endif
    PC_PROFILE_END(PCP_PRESENT, timer);
    return 1;
}

void PC_VitaGpuFrameStart(void) {
#ifdef VH_VITA_60FPS
    if (g_pcTargetFps == 60 || s_fps.diag) {
        if (s_fps.diag || s_fps.adaptive) s_fps.frameStart = sceKernelGetProcessTimeWide();
        ++s_fps.generation;
        s_fps.drawPage = -1;
    }
#endif
#ifdef VH_VITA_FAST_GAMEPLAY
    if (s_gameFastTargets != g_vitaGpuSchedule) {
        s_gameFastTargets = g_vitaGpuSchedule;
        PC_LOG("[gxm-schedule] draw=%u mode=%c\n", s_drawFrame, s_gameFastTargets ? 'C' : 'A');
    }
#endif
    s_stats.last = s_stats.usedGpu = s_stats.usedCpu = 0;
    s_stats.frameTransitions = 0;
}

void PC_VitaGpuSoftware(VitaGpuResult reason, unsigned count) {
    s_stats.reasons[reason] += count;
}

void PC_VitaGpuSoftwareDraw(unsigned count) {
    if (!count) return;
    if (s_stats.last == 1) { s_stats.frameTransitions++; tick.gpuToCpu++; }
    s_stats.last = 2;
    s_stats.usedCpu = 1;
    s_stats.cpu += count;
}

void PC_VitaGpuFrameEnd(void) {
#ifdef VH_VITA_60FPS
    if (g_pcTargetFps == 60 || s_fps.diag) {
        int page = s_fps.drawPage;
        if (page >= 0 && (s_stats.usedGpu || s_stats.usedCpu)) {
            s_fps.pageDraw[page] = s_fps.generation;
            s_fps.page[page].wide = s_wide.scope && s_wide.valid[page] == s_wide.scope;
            if (s_fps.capture && s_fps.page[page].generation == s_fps.generation) FpsKick(page);
        }
        s_fps.capture = 0;
        if (s_fps.frameStart) {
            unsigned work = sceKernelGetProcessTimeWide() - s_fps.frameStart;
            s_fps.nativeUs += work;
            s_fps.nativeFrames++;
            if (s_fps.adaptive) {
                if (work > 25000) {
                    s_fps.recovery = 0;
                    if (++s_fps.slow >= 3) s_fps.suspended = 1;
                } else {
                    s_fps.slow = 0;
                    if (s_fps.suspended && work < 17000 && ++s_fps.recovery >= 24)
                        s_fps.suspended = s_fps.recovery = 0;
                    if (work >= 17000) s_fps.recovery = 0;
                }
            }
        }
    }
#endif
#ifdef VH_VITA_WIDESCREEN
    s_wide.drawing = 0;
#endif
#ifdef VH_VITA_FAST_GAMEPLAY
    /* All batch geometry was flushed while its shader bindings were live.
     * Returning to the display does not resolve or invalidate PS1 VRAM. */
    if (!TrcBenchActive()) PC_VitaGpuPrepareDisplay();
#endif
    static const char *const reasons[] = {
        "", "dither", "wrapped texture", "framebuffer feedback", "atlas", "vertex capacity", "short run", "submission error",
        "draw state", "packet", "ABR0", "ABR1", "ABR2", "ABR3",
        "blend unavailable", "blend geometry", "folded quad", "overlapping blend batch", "empty", "local effects patch", "missing interpolation backing layer"
    };
    if (!s_enabled) return;
    s_stats.gpuFrames += s_stats.usedGpu;
    s_stats.mixedFrames += s_stats.usedGpu && s_stats.usedCpu;
    s_stats.transitions += s_stats.frameTransitions;
    if (s_stats.frameTransitions > s_stats.maxTransitions) s_stats.maxTransitions = s_stats.frameTransitions;
    if (++s_stats.frames != 120) return;
    if (g_pcProfile) {
        if (s_denseEffectPatches) PC_LOG("[gxm-dense] orderedNativePatches=%u\n", s_denseEffectPatches);
        PC_LOG("[atlas-cache] live=%u peak=%u limit=%u lookups=%u probes=%u superset=%u evictions=%u "
               "invalidations=%u shelfResets=%u wideRetries=%u shelf=%u,%u+%u\n",
               s_atlasIndex.live, s_cache.peak, s_atlasIndex.limit, s_cache.lookups, s_cache.probes,
               s_cache.supersetHits, s_cache.evictions, s_cache.invalidations, s_cache.resets,
               s_cache.wideRetries, s_atlasX, s_atlasY, s_shelfH);
#ifdef VH_VITA_WIDESCREEN
        PC_LOG("[render-scenes] native=%u hd=%u wing=%u\n",
               s_wide.nativeScenes, s_wide.hdScenes, s_wide.scenes);
        if (s_wide.requested)
            PC_LOG("[wide-profile] attempts=%u frames=%u shown=%u targetScenes=%u vertices=%u rejects=%u lastGpuReason=%u "
                   "workMs=%.2f submitMs=%.2f waits=%u atlasBytes=%llu nominalClearBytes=%llu wingSampleBytes=%llu destinationCopyBytes=%llu blendScenes=%u"
                   " atlasBudget=%u atlasEntries=%u atlasShelf=%u atlasUploadError=%u"
                   " centerBlocked=%u denseCenters=%u denseShown=%u\n",
                   s_wide.attempts, s_wide.frames, s_wide.shown, s_wide.scenes, s_wide.vertices, s_wide.rejects, s_wide.lastFailure,
                   1000.0 * s_wide.workTicks / SDL_GetPerformanceFrequency(),
                   1000.0 * s_wide.submitTicks / SDL_GetPerformanceFrequency(), s_wide.waits,
                   (unsigned long long)s_wide.uploadBytes, (unsigned long long)s_wide.clearBytes,
                   (unsigned long long)s_wide.sampledBytes, (unsigned long long)s_wide.snapshotBytes, s_wide.blendScenes,
                   s_wide.atlasBudget, s_wide.atlasEntries,
                   s_wide.atlasShelf, s_wide.atlasUploadError,
                   s_wide.centerBlocked, s_wide.denseCenters, s_wide.denseShown);
#endif
#ifdef VH_VITA_HIRES_FAST
        unsigned copies = s_hiresBatches;
#ifdef VH_MULTICORE_V2
        copies -= s_hiresOmitted;
#endif
        PC_LOG("[gxm-hires] active=%dx%d mappedColorBytes=%u batches=%u blends=%u nativeSeeds=%u"
               " patches=%u patchBytes=%u nominalCopyBytes=%llu nativeResolves=%u nativeResolvePixels=%u\n",
               s_hiresEnabled ? HIRES_WIDTH : WIDTH, s_hiresEnabled ? HIRES_HEIGHT : HEIGHT,
               s_hiresColorBytes, s_hiresBatches, s_hiresBlends, s_hiresSeeds, s_hiresPatches, s_hiresPatchBytes,
               (unsigned long long)copies * HIRES_WIDTH * HIRES_HEIGHT * 4,
               s_stats.reads, s_stats.readPixels);
#ifdef VH_MULTICORE_V2
        PC_LOG("[gxm-hires-opaque] enabled=%d copiesOmitted=%u scenesOmitted=%u nominalBytesAvoided=%llu\n",
               s_hiresOpaque, s_hiresOmitted, s_hiresScenesOmitted,
               (unsigned long long)(s_hiresOmitted + s_hiresScenesOmitted) * HIRES_WIDTH * HIRES_HEIGHT * 4);
#endif
#endif
        PC_LOG( "[gxm] %u GPU-only, %u mixed, %u software/empty frames | primitives GPU %u (blend shader %u) CPU %u"
                " | transitions/frame %.2f (max %u) | waits %u | pixels read %u patched %u\n",
                s_stats.gpuFrames - s_stats.mixedFrames, s_stats.mixedFrames, s_stats.frames - s_stats.gpuFrames,
                s_stats.gpu, s_stats.blendGpu, s_stats.cpu, (double)s_stats.transitions / s_stats.frames, s_stats.maxTransitions,
                s_stats.waits, s_stats.readPixels, s_stats.patchPixels);
        PC_LOG( "[gxm] fallback");
        for (unsigned i = 1; i < VITA_GPU_REASON_COUNT; i++)
            if (s_stats.reasons[i]) PC_LOG( " | %s %u", reasons[i], s_stats.reasons[i]);
        PC_LOG("\n");
    }
    memset(&s_stats, 0, sizeof(s_stats));
    s_denseEffectPatches = 0;
    memset(&s_cache, 0, sizeof(s_cache));
    s_cache.peak = s_atlasIndex.live;
#ifdef VH_VITA_WIDESCREEN
    s_wide.attempts = s_wide.frames = s_wide.shown = s_wide.scenes = s_wide.vertices = s_wide.rejects = s_wide.waits = 0;
    s_wide.lastFailure = 0;
    s_wide.centerBlocked = s_wide.denseCenters = s_wide.denseShown = 0;
    s_wide.blendScenes = 0;
    s_wide.snapshotBytes = 0;
    s_wide.nativeScenes = s_wide.hdScenes = 0;
    s_wide.atlasBudget = s_wide.atlasEntries = s_wide.atlasShelf = s_wide.atlasUploadError = 0;
    s_wide.workTicks = s_wide.submitTicks = s_wide.uploadBytes = s_wide.clearBytes = s_wide.sampledBytes = 0;
#endif
#ifdef VH_VITA_HIRES_FAST
    s_hiresBatches = s_hiresBlends = s_hiresSeeds = s_hiresPatches = s_hiresPatchBytes = 0;
#ifdef VH_MULTICORE_V2
    s_hiresOmitted = s_hiresScenesOmitted = 0;
#endif
#endif
}
