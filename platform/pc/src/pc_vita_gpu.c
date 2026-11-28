/* The SDL Vita GXM renderer supplies the shader and display queue. This backend
 * submits PS1 geometry to it in order and tracks CPU/GPU ownership of VRAM. */
#include "pc_vita_log.h"
#include <SDL2/SDL.h>
#ifdef VH_VITAGL
#include "pc_vitagl.h"
#endif
#include <psp2/gxm.h>
#include <psp2/kernel/modulemgr.h>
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
#if defined(VH_VITA_DIAGNOSTICS) && !defined(VH_VITAGL)
#include "pc_bench_pixels.h"
#endif
#include "pc_profile.h"

enum { WIDTH = 320, HEIGHT = 240, ATLAS_SIZE = 1024, MAX_TEXTURES = 512, MAX_VERTS = 24576 };
typedef struct {
    SDL_Texture *texture;
    const SceGxmTexture *sampler;
    uint32_t *pixels;
    unsigned pitch;
} ColorSurface;
typedef struct {
    RECT rect;
    ColorSurface buffers[2];
    int front, valid, dirty;
} DrawSurface;
typedef struct {
    SDL_Rect uv, location;
    RECT pixels, palette;
    int page, clut, rgb, valid, hasSTP, blend;
    uint32_t window;
} AtlasEntry;

static SceGxmContext *s_context;
static ColorSurface *s_capture;
static const SceGxmTexture **s_samplerCapture;
static SDL_Renderer *s_renderer;
static SDL_Texture *s_atlas, *s_seed;
static const SceGxmTexture *s_atlasSampler, *s_seedSampler;
static DrawSurface s_surfaces[2] = {
    { .rect = { 0, 16, WIDTH, HEIGHT } }, { .rect = { 0, 272, WIDTH, HEIGHT } }
};
static DrawSurface *s_draw;
static AtlasEntry s_entries[MAX_TEXTURES];
static unsigned s_entriesUsed, s_atlasX = 4, s_atlasY = 4, s_shelfH;
static int s_atlasNeedsReset;
static SDL_Vertex s_vertices[MAX_VERTS];
static SDL_Rect s_blendRects[MAX_VERTS / 6];
static int s_count, s_primitiveCount, s_enabled, s_blendEnabled, s_blending;
#ifdef VH_VITA_FAST_GAMEPLAY
int g_vitaGpuSchedule = 1; /* A=0, C=1, selected at the next DrawOTag. */
static int s_gameFastTargets;
#endif
static uint32_t s_upload[WIDTH * HEIGHT];
static struct {
    unsigned frames, gpuFrames, mixedFrames, gpu, blendGpu, cpu, transitions, frameTransitions, maxTransitions;
    unsigned waits, readPixels, patchPixels, reasons[VITA_GPU_REASON_COUNT];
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
    int result, affine;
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
    if (rc == 0 && s_capture && w == WIDTH && h == HEIGHT && stride >= w &&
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
    return BenchCheck("sceGxmBeginScene",
                      __real_sceGxmBeginScene(ctx, flags, target, region, vertexSync, fragmentSync, color, depth));
}
int __real_sceGxmEndScene(SceGxmContext *, const SceGxmNotification *, const SceGxmNotification *);
int __wrap_sceGxmEndScene(SceGxmContext *ctx, const SceGxmNotification *vertex,
                          const SceGxmNotification *fragment) {
    if (s_benchInDraw && !s_benchPresenting && ctx == s_context) s_benchEnds++;
    return BenchCheck("sceGxmEndScene", __real_sceGxmEndScene(ctx, vertex, fragment));
}

int __real_sceGxmDraw(SceGxmContext *, SceGxmPrimitiveType, SceGxmIndexFormat, const void *, unsigned);
int __wrap_sceGxmDraw(SceGxmContext *ctx, SceGxmPrimitiveType primitive, SceGxmIndexFormat format,
                    const void *indices, unsigned count) {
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
    } else if (++s_blendPass.draws == 1) {
        call = "sceGxmDraw(seed)";
        rc = count == 6 ? __real_sceGxmDraw(ctx, primitive, format, indices, count) : -1;
        if (count != 6) call = "blend draw contract (seed index count)";
    } else if (s_blendPass.draws != 2 || count != s_blendPass.count || s_blendPass.result) {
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
    sceGxmFinish(s_context);
    PC_PROFILE_END(PCP_GXM_FINISH, finish);
#endif
    s_gpuIdle = 1;
    PC_PROFILE_END(PCP_GXM_SYNC, timer);
    s_stats.waits++; tick.waits++;
}

static void InvalidateAtlas(const RECT *rect) {
    for (unsigned i = 0; i < s_entriesUsed; i++)
        if (!rect || Overlaps(rect, &s_entries[i].pixels) || Overlaps(rect, &s_entries[i].palette))
            { tick.invalidations += s_entries[i].valid; s_entries[i].valid = 0; }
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
    tick.readbacks++;
    s_stats.readPixels += rect->w * rect->h; tick.readPixels += rect->w * rect->h;
}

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
        if (write) s->valid = 0;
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
    if (!s_enabled || !surface || !surface->valid) return 0;
    s_draw = surface;
    /* The mapped render targets are uncached CDRAM in SDL's GXM backend.
     * Finish before reading or editing the current front surface. */
    FinishGpu();
    if (s_draw->dirty) ReadSurface(s_draw, patch);
    return 1;
}

void PC_VitaGpuPatchEnd(const RECT *patch) {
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

void PC_VitaGpuInit(SDL_Renderer *renderer) {
    SDL_RendererInfo info;
    const char *setting = getenv("VH_VITA_GPU");
    const char *accurate = getenv("VH_ACCURATE");
#ifndef VH_VITAGL
    if (!s_context) {
        PC_LOG("[renderer] software primitives: SDL GXM context unavailable\n");
        return;
    }
#endif
    if ((setting && !strcmp(setting, "0")) ||
        (getenv("VH_GPU_RECORD") && !TrcRecordingGxm()) || getenv("VH_VRAM_DUMP") || getenv("VH_GPU_PRIM_LOG") ||
        getenv("VH_TILELOG") || getenv("VH_CAM_OSD") || (accurate && accurate[0] == '0')) {
        PC_LOG("[renderer] software primitives: configuration or capture mode\n");
        return;
    }
#ifndef VH_VITAGL
    if (SDL_GetRendererInfo(renderer, &info) || !info.name || strcmp(info.name, "VITA gxm") ||
        !(info.flags & SDL_RENDERER_TARGETTEXTURE)) {
        PC_LOG("[renderer] software primitives: incompatible SDL renderer\n");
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

int PC_VitaGpuBegin(const RECT *clip) {
    if (!s_enabled) return 0;
    s_draw = FindSurface(clip);
    s_count = s_primitiveCount = 0;
    s_blending = 0;
    s_affineQuads = s_directQuads = s_uvSpanQuads = 0;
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
    if (s_atlasNeedsReset) {
        FinishGpu();
        s_entriesUsed = s_shelfH = 0;
        s_atlasX = s_atlasY = 4;
        s_atlasNeedsReset = 0;
        tick.atlasResets++;
    }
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
                               int page, int clut, int r, int g, int b, int blend, VitaGpuResult *failure) {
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
    AtlasEntry *entry;
    PcProfileTime timer;
    page &= 0x19f; /* strip the semi-transparency mode from the texture key */
    for (unsigned i = 0; i < s_entriesUsed; i++) {
        entry = &s_entries[i];
        if (entry->valid && entry->page == page && entry->clut == clut &&
            entry->rgb == rgb && entry->window == window && entry->blend == blend &&
            SDL_RectEquals(uv, &entry->uv)) {
            if (!Overlaps(&s_draw->rect, &entry->pixels) && !Overlaps(&s_draw->rect, &entry->palette)) {
                tick.atlasHits++;
                return entry;
            }
            *failure = VITA_GPU_FEEDBACK;
            return NULL;
        }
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
    if (s_entriesUsed == MAX_TEXTURES) {
        s_atlasNeedsReset = 1;
        return NULL;
    }
    if (s_atlasX + uv->w > ATLAS_SIZE - 4) {
        s_atlasY += s_shelfH;
        s_atlasX = 4;
        s_shelfH = 0;
    }
    if (s_atlasY + uv->h > ATLAS_SIZE - 4) {
        s_atlasNeedsReset = 1;
        return NULL;
    }

    PC_VitaGpuAccess(&words, 0);
    if (palette.w) PC_VitaGpuAccess(&palette, 0);
    entry = &s_entries[s_entriesUsed];
    *entry = (AtlasEntry){ .uv = *uv, .location = {s_atlasX, s_atlasY, uv->w, uv->h},
                           .pixels = words, .palette = palette, .page = page, .clut = clut,
                           .rgb = rgb, .window = window, .blend = blend };
    timer = PC_PROFILE_START();
    for (int y = 0; y < uv->h; y++) {
        for (int x = 0; x < uv->w; x++) {
            int u = ((uv->x + x) & ~maskU) | zeroU;
            int v = ((uv->y + y) & ~maskV) | zeroV;
            unsigned c = vram[baseY + v][baseX + (u >> shift)];
            if (depth == 0) c = vram[palette.y][palette.x + ((c >> (4 * (u & 3))) & 15)];
            if (depth == 1) c = vram[palette.y][palette.x + ((c >> (8 * (u & 1))) & 255)];
            entry->hasSTP |= (c & 0x8000) != 0;
            unsigned alpha = c ? (blend && (c & 0x8000) ? 128 : 255) : 0;
            s_upload[y * uv->w + x] = PackABGR(Lit5(c & 31, r), Lit5((c >> 5) & 31, g),
                                               Lit5((c >> 10) & 31, b), alpha);
        }
    }
    if (BenchCheck("SDL_UpdateTexture(atlas entry)",
                   SDL_UpdateTexture(s_atlas, &entry->location, s_upload, uv->w * sizeof(*s_upload)))) {
        PC_PROFILE_END(PCP_GXM_ATLAS, timer);
        PC_PROFILE_END(PCP_GXM_UPLOAD, timer);
        return NULL;
    }
    PC_PROFILE_END(PCP_GXM_ATLAS, timer);
    PC_PROFILE_END(PCP_GXM_UPLOAD, timer);
    s_atlasX += uv->w;
    if ((unsigned)uv->h > s_shelfH) s_shelfH = (unsigned)uv->h;
    unsigned bytes = 4 * uv->w * uv->h;
    tick.uploads++; tick.uploadBytes += bytes;
    tick.atlasUploads++; tick.atlasBytes += bytes;
    s_entriesUsed++;
    entry->valid = 1;
    return entry;
}

static AtlasEntry *QuadTexture(const RenderCtx *ctx, const RVert v[4],
                               int page, int clut, int r, int g, int b, int blend, VitaGpuResult *failure) {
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
    return FindTexture(&(SDL_Rect){u0, v0, u1 - u0 + 1, v1 - v0 + 1}, ctx, page, clut, r, g, b, blend, failure);
}


typedef struct {
    short x, y, width, u, v, du, dv;
} TexturedRun;

typedef struct {
    int count, limit, rejected, second;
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
        if (abs(stepU) > 4 || abs(stepV) > 4) stepU = stepV = 0;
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

static VitaGpuResult QueueTexturedSpans(const RenderCtx *ctx, const RVert v[4],
                                        int page, int clut, int r, int g, int b, int semi, int abr) {
    TexturedSpans spans = {.limit = (MAX_VERTS - s_count) / 6,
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
    const AtlasEntry *entry = FindTexture(&uv, ctx, page, clut, r, g, b, semi, &failure);
    if (!entry) return failure;
    SDL_Color color = semi ? (SDL_Color){255, 255, 255, abr} : (SDL_Color){255, 255, 255, 255};
    for (int i = 0; i < spans.count; i++) QueueTexturedRun(&s_spanRuns[i], entry, color);
    s_blendRects[s_primitiveCount++] = bounds;
    s_blending = semi;
    tick.spanPrimitives++;
    tick.spanRuns += spans.count;
    return VITA_GPU_OK;
}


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
                                   int page, int clut, int r, int g, int b, int semi, int abr) {
    const RECT *clip = &s_draw->rect;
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
    long long uv[2][3][2];
    int valid[2];
    int u0 = 255, u1 = 0, v0 = 255, v1 = 0;
    for (int t = 0; t < 2; ++t) {
        valid[t] = PC_RasterTriangleUv(tri[t], uv[t]);
        if (!valid[t]) continue;
        for (int j = 0; j < 3; ++j) {
            long long uq = uv[t][j][0], vq = uv[t][j][1];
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
                                         ctx, page, clut, r, g, b, 0, &failure);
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
                {p->x + ctx->ofsX - clip->x + 0.5f, p->y + ctx->ofsY - clip->y + 0.5f},
                tile, {(uv[t][j][0] - u0 * PC_RASTER_UV_ONE) * scale,
                       (uv[t][j][1] - v0 * PC_RASTER_UV_ONE) * scale}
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
        if ((IrregularQuad(v) || NeedsExactUV(v)) &&
            (v[0].u != v[1].u || v[0].u != v[2].u || v[0].u != v[3].u ||
             v[0].v != v[1].v || v[0].v != v[2].v || v[0].v != v[3].v)) {
            failure = QueueAffineUv(ctx, v, page, clut, r, g, b, semi, abr);
            if (failure != VITA_GPU_WRAP) return failure;
            if (semi) return VITA_GPU_ABR0 + abr;
            if (!s_texturedSpans) return VITA_GPU_BLEND_SHAPE;
            failure = QueueTexturedSpans(ctx, v, page, clut, r, g, b, 0, abr);
            s_uvSpanQuads += failure == VITA_GPU_OK;
            return failure;
        }
#endif
        entry = QuadTexture(ctx, v, page, clut, r, g, b, 0, &failure);
        if (!entry) {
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
    s_directQuads += textured;
    s_primitiveCount++;
    return VITA_GPU_OK;
}

VitaGpuResult PC_VitaGpuBlendQuad(const RenderCtx *ctx, const RVert v[4],
                                 int r, int g, int b, int textured, int page, int clut, int abr) {
    if (!s_blendEnabled) return VITA_GPU_BLEND_UNAVAILABLE;
    if (s_count > MAX_VERTS - 6) return VITA_GPU_CAPACITY;
    if (NeedsDither(ctx,textured,r,g,b) && (textured || !s_flatPolygons)) return VITA_GPU_DITHER;
    int w = v[1].x - v[0].x, h = v[2].y - v[0].y;
    int du = v[1].u - v[0].u, dv = v[2].v - v[0].v;
    int irregular = IrregularQuad(v), skewedUV = textured && NeedsExactUV(v);
    if (textured && (irregular || skewedUV))
        return s_texturedSpans ? QueueTexturedSpans(ctx, v, page, clut, r, g, b, 1, abr)
                               : VITA_GPU_BLEND_SHAPE;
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
    for (int i = 0; i < s_primitiveCount; i++)
        if (SDL_HasIntersection(&rect, &s_blendRects[i])) return VITA_GPU_BLEND_OVERLAP;
    VitaGpuResult failure;
    const AtlasEntry *entry = textured ? QuadTexture(ctx, v, page, clut, r, g, b, 1, &failure) : NULL;
    if (textured && !entry) {
        if (failure == VITA_GPU_WRAP && s_texturedSpans)
            return QueueTexturedSpans(ctx, v, page, clut, r, g, b, 1, abr);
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

int PC_VitaGpuSubmit(void) {
    int next = s_draw->front ^ 1, result;
    ColorSurface *out = &s_draw->buffers[next];
    SDL_Texture *seed;
    const SceGxmTexture *sampler;
    PcProfileTime timer, blendTimer;
    if (!s_count) return 0;
    PcProfileTime acquire = PC_PROFILE_START();
    if (!out->texture) {
        s_capture = out;
        out->texture = MakeTexture(SDL_TEXTUREACCESS_TARGET, WIDTH, HEIGHT, SDL_BLENDMODE_NONE, &out->sampler);
        s_capture = NULL;
        if (!out->texture || !out->pixels) {
            if (out->texture) BenchCheck("sceGxmColorSurfaceInit(mapping)", -1);
            if (out->texture) SDL_DestroyTexture(out->texture);
            memset(out, 0, sizeof(*out));
            return 0;
        }
    }
    PC_PROFILE_END(PCP_GXM_ACQUIRE, acquire);
    if (!SeedSurface(&seed, &sampler)) return 0;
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
    if (s_blending || s_affineQuads) {
        s_blendPass.background = s_blending ? sampler : NULL;
        s_blendPass.affine = !s_blending && s_affineQuads;
        s_blendPass.draws = s_blendPass.result = 0;
        s_blendPass.count = s_count;
    }
    result = BenchCheck("SDL_RenderCopy(seed)", SDL_RenderCopy(s_renderer, seed, NULL, NULL));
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
    if (s_blending || s_affineQuads) {
        if (s_blendPass.draws != 2 || s_blendPass.result) {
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
        s_blendPass.affine = 0;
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
    s_benchBytes = s_benchSeedBytes = s_benchAtlasBytes = s_benchPatchBytes = s_benchPrepBytes = 0;
    s_benchAtlasUploads = s_benchPatchUploads = s_benchInvalidations = 0;
    s_benchAffineQuads = s_benchDirectQuads = s_benchUvSpanQuads = 0;
    s_benchBlends = s_benchSeeds = s_benchPrepUploads = s_benchPrepWaits = s_benchPrepReads = 0;
    PC_VitaGpuTickBegin();
}
void PC_VitaGpuBenchEndDraw(void) {
    if (s_renderer && SDL_GetRenderTarget(s_renderer)) {
        if (s_benchInDraw) s_benchTargets++;
        BenchCheck("SDL_SetRenderTarget(end draw)", SDL_SetRenderTarget(s_renderer, NULL));
    }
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
    PC_LOG("[bench-transfer] seeds=%u seedBytes=%llu atlasUploads=%u atlasBytes=%llu "
           "patchUploads=%u patchBytes=%llu invalidations=%u prepUploads=%u prepBytes=%llu prepWaits=%u prepReads=%u\n",
           s_benchSeeds, (unsigned long long)s_benchSeedBytes, s_benchAtlasUploads,
           (unsigned long long)s_benchAtlasBytes, s_benchPatchUploads,
           (unsigned long long)s_benchPatchBytes, s_benchInvalidations, s_benchPrepUploads,
           (unsigned long long)s_benchPrepBytes, s_benchPrepWaits, s_benchPrepReads);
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
        s_entriesUsed = s_shelfH = 0;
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
            const AtlasEntry *entry = FindTexture(&(SDL_Rect){0,0,4,1}, &ctx, page, clut, 117,117,117, 0, &failure);
            ok = entry != NULL;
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

int PC_VitaGpuPresent(const RECT *rect) {
    DrawSurface *surface = FindSurface(rect);
    PcProfileTime timer;
    if (!s_enabled || !surface || !surface->valid) return 0;
    timer = PC_PROFILE_START();
    s_gpuIdle = 0;
    const SDL_Rect dst = {117, 0, 725, 544};
    SDL_SetRenderDrawColor(s_renderer, 0, 0, 0, 255);
    if (SDL_RenderClear(s_renderer) ||
        SDL_RenderCopy(s_renderer, surface->buffers[surface->front].texture, NULL, &dst))
        return 0;
#ifdef VH_VITA_DIAGNOSTICS
    extern void PC_GpuDrawSlowOverlay(SDL_Renderer *renderer);
    PC_GpuDrawSlowOverlay(s_renderer);
#endif
    SDL_RenderPresent(s_renderer);
    PC_PROFILE_END(PCP_PRESENT, timer);
    return 1;
}

void PC_VitaGpuFrameStart(void) {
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
#ifdef VH_VITA_FAST_GAMEPLAY
    /* All batch geometry was flushed while its shader bindings were live.
     * Returning to the display does not resolve or invalidate PS1 VRAM. */
    if (!TrcBenchActive()) PC_VitaGpuPrepareDisplay();
#endif
    static const char *const reasons[] = {
        "", "dither", "wrapped texture", "framebuffer feedback", "atlas", "vertex capacity", "short run", "submission error",
        "draw state", "packet", "ABR0", "ABR1", "ABR2", "ABR3",
        "blend unavailable", "blend geometry", "folded quad", "overlapping blend batch", "empty", "local effects patch"
    };
    if (!s_enabled) return;
    s_stats.gpuFrames += s_stats.usedGpu;
    s_stats.mixedFrames += s_stats.usedGpu && s_stats.usedCpu;
    s_stats.transitions += s_stats.frameTransitions;
    if (s_stats.frameTransitions > s_stats.maxTransitions) s_stats.maxTransitions = s_stats.frameTransitions;
    if (++s_stats.frames != 120) return;
    if (g_pcProfile) {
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
}
