#ifndef VH_PC_VITA_GPU_H
#define VH_PC_VITA_GPU_H

#include "pc_gpu_internal.h"
struct SDL_Renderer;

void PC_VitaGpuInit(struct SDL_Renderer *renderer);
#ifdef VH_MULTICORE_V2
void PC_VitaRenderWorkerReport(int report);
#endif
#ifdef VH_VITA_FAST_GAMEPLAY
extern int g_vitaGpuSchedule;
int PC_VitaGpuPrepareDisplay(void);
#endif
#ifdef VH_VITA_HIRES_FAST
extern int g_vitaGxmScale;
int PC_VitaGpuActiveScale(void);
#endif
int PC_VitaGpuBlendActive(void);
int PC_VitaGpuEnabled(void);
void PC_VitaGpuBenchReset(void);
void PC_VitaGpuBenchAccumulate(void);
void PC_VitaGpuBenchCaptureSdlLog(int active);
void PC_VitaGpuBenchDrawStart(void);
void PC_VitaGpuBenchDraw(unsigned draw, unsigned tick);
void PC_VitaGpuBenchBatch(unsigned primitive);
int PC_VitaGpuBenchFailed(void);
int PC_VitaGpuBenchHasBlendDraws(void);
int PC_VitaGpuBenchHasDensePatches(void);
void PC_VitaGpuBenchPresenting(int present);
void PC_VitaGpuTickBegin(void);
void PC_VitaGpuBenchEndDraw(void);
void PC_VitaGpuBenchDrain(void);
void PC_VitaGpuBenchReport(void);
int PC_VitaGpuBegin(const RECT *clip);
typedef enum {
    VITA_GPU_OK,
    VITA_GPU_DITHER, VITA_GPU_WRAP, VITA_GPU_FEEDBACK, VITA_GPU_ATLAS, VITA_GPU_CAPACITY, VITA_GPU_SHORT,
    VITA_GPU_SUBMIT, VITA_GPU_STATE, VITA_GPU_PACKET,
    VITA_GPU_ABR0, VITA_GPU_ABR1, VITA_GPU_ABR2, VITA_GPU_ABR3,
    VITA_GPU_BLEND_UNAVAILABLE, VITA_GPU_BLEND_SHAPE, VITA_GPU_BLEND_FOLDED, VITA_GPU_BLEND_OVERLAP,
    VITA_GPU_EMPTY, VITA_GPU_EFFECT_PATCH, VITA_GPU_FPS_BACKDROP,
    VITA_GPU_REASON_COUNT
} VitaGpuResult;
#ifdef VH_VITA_60FPS
#include "pc_fps_geometry.h"
unsigned PC_FpsSaveCommands(int page, int count, int capture);
void PC_FpsCaptureDraw(const RECT *clip, int count);
int PC_FpsCanCapture(void);
void PC_FpsPrepareAsync(int older, int newer, unsigned generation, const PcFpsProjection *projection,
                        int yaw, int pitch, int wide);
int PC_FpsReady(int older, int newer, unsigned generation, const PcFpsProjection *projection,
                int yaw, int pitch, int wide, VitaGpuResult *result, unsigned *motion, unsigned *workUs);
VitaGpuResult PC_FpsStagePrepared(void);
int PC_FpsOutOfTime(void);
VitaGpuResult PC_FpsQueue(const RenderCtx *ctx, const RVert v[4], const RVert original[4],
                         int r, int g, int b, int textured, int page, int clut,
                         int semi, int abr, int panorama, int portrait, int clipCenter);
#endif
#ifdef VH_VITA_WIDESCREEN
void PC_VitaWideNativeFallback(const RECT *clip, VitaGpuResult result);
#endif
#ifdef VH_VITA_WIDESCREEN
void PC_VitaWideFrame(const RECT *clip);
int PC_VitaWideBegin(const RECT *clip);
int PC_VitaWideRetry(void);
void PC_VitaWideEnd(VitaGpuResult result);
VitaGpuResult PC_VitaWideQueue(const RenderCtx *ctx, const RVert vertices[4],
                               int r, int g, int b, int textured, int page, int clut,
                               int semi, int abr, int panorama);
VitaGpuResult PC_VitaGpuPanorama(const RenderCtx *ctx, const RVert vertices[4],
                               int r, int g, int b, int page, int clut);
#endif
VitaGpuResult PC_VitaGpuQuad(const RenderCtx *ctx, const RVert vertices[4],
                            int r, int g, int b, int textured, int page, int clut, int semi, int abr);
VitaGpuResult PC_VitaGpuBlendQuad(const RenderCtx *ctx, const RVert vertices[4],
                                 int r, int g, int b, int textured, int page, int clut, int abr);
int PC_VitaGpuSubmit(void);
void PC_VitaGpuAccess(const RECT *rect, int write);
int PC_VitaGpuResolveTexture(const RenderCtx *ctx, const RVert v[4], int page, int clut);
int PC_VitaGpuStableSource(int page, int clut);
int PC_VitaGpuPatchBegin(const RECT *clip, const RECT *patch);
void PC_VitaGpuPatchEnd(const RECT *patch);
void PC_VitaGpuDenseEffectPatch(void);
#ifdef VH_VITA_WIDESCREEN
void PC_VitaGpuDensePatchBounds(const RECT *clip, RECT *patch);
void PC_VitaGpuDensePatchCenter(const RECT *clip);
VitaGpuResult PC_VitaGpuPortrait(const RenderCtx *ctx, const RVert v[4],
                               int r, int g, int b, int page, int clut);
#endif
int PC_VitaGpuPresent(const RECT *rect);
void PC_VitaGpuFrameStart(void);
void PC_VitaGpuSoftware(VitaGpuResult reason, unsigned count);
void PC_VitaGpuSoftwareDraw(unsigned count);
void PC_VitaGpuFrameEnd(void);
unsigned short (*PC_GpuVramRaw(void))[PC_GPU_VRAM_W];

#ifdef VH_VITA_H264
int PC_VitaGpuSyncMovieUpload(struct SDL_Renderer *renderer);
#endif
#endif
