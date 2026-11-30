/* PC backend for the PSX GPU: the PsyQ libgpu API surface, VRAM transfers into the 1 MB BGR555
 * buffer, the ordering-table token bridge and the DrawOTag walker. Rasterization lives in
 * pc_raster.c. See docs/pc-port/subsystems/gpu.md. */
#include "pc_vita_log.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef VH_WIDE_VALIDATE
#include <SDL2/SDL.h>
#endif

#include "PsyQ/libgpu.h"
#include "pc_lang.h"       /* PC_LangPatchFwdUpload: pack glyphs stamped into the F_WD sheet upload */
#include "pc_platform.h"
#include "pc_profile.h"
#if defined(VH_VITA_WIDESCREEN) || defined(VH_WIDE_VALIDATE)
#include "pc_vita_wide.h"
#include "pc_vita_wide_geometry.h"
#endif
#ifdef VH_VITA_GPU
#include "pc_vita_gpu.h"
#ifdef VH_MULTICORE_V2
#include <SDL2/SDL.h>
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#endif
#endif
static unsigned transfers[4], transferBytes[4];
static void CountTransfer(unsigned operation, const RECT *rect) {
#ifdef VH_FRAME_PROFILE
    if (!g_pcProfile) return;
#endif
    transfers[operation]++;
    if (rect->w > 0 && rect->h > 0)
        transferBytes[operation] += 2u * rect->w * rect->h;
}
#define COUNT_TRANSFER(i) CountTransfer(i, rect)
#define GPU_ACCESS(rect, write) PC_VitaGpuAccess(rect, write)
#define VRAM_AFTER_ACCESS() PC_GpuVramRaw()
#else
#define COUNT_TRANSFER(i) ((void)0)
#define GPU_ACCESS(rect, write) ((void)0)
#define VRAM_AFTER_ACCESS() PC_GpuVram()
#endif
#include "pc_gpu_internal.h"   /* seams with the extracted subsystem TUs (pc_gpu_trace.c, ...) */

#define VRAM_W 1024
#define VRAM_H 512

unsigned s_drawFrame = 0; /* incremented per DrawOTag; ties prim log to VRAM dumps + libgte VH_GTE_LOG */

static DRAWENV s_drawEnv;
static DISPENV s_dispEnv;
static int s_drawModeAbr = 0;   /* last SetDrawMode-configured semi-trans mode */
static int s_drawModeDither = 0;/* GP0(E1h).9 dither-enable, from DRAWENV.dtd / SetDrawMode / DR_MODE.
                                 * The battle field runs with dtd=0 (states/game_setup.c), so terrain/UI
                                 * must NOT be dithered; only dtd=1 scenes (some effects) are. */
static int s_drawModeTPage = 0; /* last SetDrawMode-configured tpage -- SPRT/TILE have no tpage
                                  * field of their own on real hardware (unlike POLY_FT4) */

/* Texture window state (GP0(E2h)): set by SetDrawMode's `tw` RECT via DR_MODE, applied per texel in
 * SampleTexture, and persistent across primitives and frames like real hardware. Mask/Offset are in
 * 8-pixel steps; mask 0 = full page. See docs/pc-port/subsystems/gpu.md, "Texture window (GP0 E2h)". */
static int s_twMaskX = 0, s_twMaskY = 0, s_twOffX = 0, s_twOffY = 0;

/* ---- GetTPage / GetClut (psx-spx "Texpage Attribute" / "Clut Attribute") */

u_short GetTPage(int tp, int abr, int x, int y) {
    return (u_short)(((x / 64) & 0xF) | (((y / 256) & 1) << 4) |
                      ((abr & 3) << 5) | ((tp & 3) << 7));
}

u_short GetClut(int x, int y) {
    return (u_short)(((x / 16) & 0x3F) | ((y & 0x1FF) << 6));
}

/* ---- environment / init ------------------------------------------------- */

int ResetGraph(int mode) {
    (void)mode;
    memset(&s_drawEnv, 0, sizeof(s_drawEnv));
    memset(&s_dispEnv, 0, sizeof(s_dispEnv));
    return 0;
}

int SetGraphDebug(int level) { (void)level; return 0; }
void SetDispMask(int mask) { (void)mask; }
int DrawSync(int mode) { (void)mode; return 0; } /* rasterization is synchronous -- nothing to wait for */

DISPENV *SetDefDispEnv(DISPENV *env, int x, int y, int w, int h) {
    memset(env, 0, sizeof(*env));
    setRECT(&env->disp, x, y, w, h);
    setRECT(&env->screen, 0, 0, w, h);
    return env;
}

DRAWENV *SetDefDrawEnv(DRAWENV *env, int x, int y, int w, int h) {
    memset(env, 0, sizeof(*env));
    setRECT(&env->clip, x, y, w, h);
    /* PsyQ's SetDefDrawEnv also sets the draw offset to the clip origin. The game's two page-flip
     * buffers differ only in clip.y (16 vs 272, states/game_setup.c); without the offset every
     * primitive lands at its raw y and one buffer never receives a pixel (alternating black frames). */
    env->ofs[0] = (short)x;
    env->ofs[1] = (short)y;
    return env;
}

DISPENV *GetDispEnv(DISPENV *env) { *env = s_dispEnv; return env; }

DISPENV *PutDispEnv(DISPENV *env) {
    /* Only records the DISPENV; presentation happens at the end of DrawOTag. Every call site pairs
     * PutDispEnv with an immediate DrawOTag and this backend rasterizes synchronously, so presenting
     * here would show the slot's previous contents. See docs/pc-port/subsystems/gpu.md, "Presentation". */
    s_dispEnv = *env;
    return env;
}

DRAWENV *PutDrawEnv(DRAWENV *env) {
    TrcWrite('E', NULL, 0, env, (u32)sizeof(*env));
    s_drawEnv = *env;
    s_drawModeDither = env->dtd ? 1 : 0;   /* GP0(E1h).9 -- persistent dither-enable state */
    return env;
}

void SetDrawMode(DR_MODE *p, int dfe, int dtd, int tpage, RECT *tw) {
    p->tag = 0;
    p->tpage = (unsigned int)tpage;
    setcode(p, PC_GPU_PRIM_DR_MODE);
    /* Pack dtd (bit 22) and the texture window (bit 23 = present; Mask = (256-size)>>3, Offset = pos>>3,
     * five bits each) into the unused r0/g0/b0 bytes so DrawOTag applies them in OT order, as hardware
     * threads GP0(E2h) through the packet stream. NULL tw leaves the window unchanged, matching PsyQ. */
    {
        u32 packed = dtd ? 0x400000u : 0;
        if (tw) {
            u32 mx = ((u32)(256 - tw->w) >> 3) & 0x1f;
            u32 my = ((u32)(256 - tw->h) >> 3) & 0x1f;
            u32 ox = ((u32)tw->x >> 3) & 0x1f;
            u32 oy = ((u32)tw->y >> 3) & 0x1f;
            packed |= 0x800000u | mx | (my << 5) | (ox << 10) | (oy << 15);
        }
        p->r0 = (u_char)(packed & 0xff);
        p->g0 = (u_char)((packed >> 8) & 0xff);
        p->b0 = (u_char)((packed >> 16) & 0xff);
    }
    (void)dfe;
}

/* ---- VRAM transfers ------------------------------------------------------
 * The TrcInit/TrcWrite calls feed the GPU trace record/replay regression harness (pc_gpu_trace.c;
 * seams in pc_gpu_internal.h). */

int LoadImage(RECT *rect, unsigned int *p) {
    COUNT_TRANSFER(0);
    PcProfileTime profileStart = PC_PROFILE_START();
    unsigned short *src = (unsigned short *)p;
    unsigned short (*vram)[VRAM_W] = VRAM_AFTER_ACCESS();
    int y;
    TrcInit();
    GPU_ACCESS(rect, 2);
    /* Language pack (pc_lang_font.c): when this upload is the F_WD glyph sheet, the pack's glyphs are
     * stamped into the SOURCE buffer first, so VRAM, the hi-res mirror, the trace and the HD hash all see
     * one image and every re-upload (LoadFWD runs per scene) re-applies it. No-op without a pack. */
    PC_LangPatchFwdUpload(rect->x, rect->y, rect->w, rect->h, src);
    if (rect->w > 0 && rect->h > 0) TrcWrite('L', rect, 8, src, (u32)(rect->w * rect->h * 2));
    /* Clip to both VRAM edges, like MoveImage: a garbage RECT (e.g. from a malformed TIM,
     * see ParseTimSection) can carry a negative x/y, which would pass the upper-bound check
     * alone and write before vram[]. */
    {
        int x0 = rect->x < 0 ? -rect->x : 0;
        int y0 = rect->y < 0 ? -rect->y : 0;
        int x1 = rect->x + rect->w > VRAM_W ? VRAM_W - rect->x : rect->w;
        int y1 = rect->y + rect->h > VRAM_H ? VRAM_H - rect->y : rect->h;
        if (x0 < x1)
            for (y = y0; y < y1; y++)
                memcpy(&vram[rect->y + y][rect->x + x0], src + y * rect->w + x0,
                       (size_t)(x1 - x0) * sizeof(*src));
    }
    HiresMirrorRect(rect->x, rect->y, rect->w, rect->h);   /* keep the hi-res FB in sync (backgrounds) */
    if (!TrcReplaying()) HdPack_OnLoad(rect, src);         /* HD pack: hash + replace/dump (env-gated) */
    PC_PROFILE_END(PCP_VRAM, profileStart);
    return 0;
}

int StoreImage(RECT *rect, unsigned int *p) {
    COUNT_TRANSFER(1);
    PcProfileTime profileStart = PC_PROFILE_START();
    unsigned short *dst = (unsigned short *)p;
    unsigned short (*vram)[VRAM_W] = VRAM_AFTER_ACCESS();
    int x, y;
    /* Clip the vram read to both edges (see LoadImage); pixels outside the clipped range
     * still get a destination write of 0, matching the original upper-bound-only fill. */
    int x0 = rect->x < 0 ? -rect->x : 0;
    int y0 = rect->y < 0 ? -rect->y : 0;
    int x1 = rect->x + rect->w > VRAM_W ? VRAM_W - rect->x : rect->w;
    int y1 = rect->y + rect->h > VRAM_H ? VRAM_H - rect->y : rect->h;
    GPU_ACCESS(rect, 0);
    for (y = 0; y < rect->h; y++)
        for (x = 0; x < rect->w; x++)
            dst[y * rect->w + x] = (y >= y0 && y < y1 && x >= x0 && x < x1)
                                        ? vram[rect->y + y][rect->x + x] : 0;
    PC_PROFILE_END(PCP_VRAM, profileStart);
    return 0;
}

int MoveImage(RECT *rect, int x, int y) {
    COUNT_TRANSFER(2);
    PcProfileTime profileStart = PC_PROFILE_START();
    unsigned short (*vram)[VRAM_W] = VRAM_AFTER_ACCESS();
    int i, j;
#ifdef VH_VITA_GPU
    RECT destination = {x, y, rect->w, rect->h};
    GPU_ACCESS(rect, 0);
    GPU_ACCESS(&destination, 1);
#endif
    { int xy[2]; xy[0] = x; xy[1] = y; TrcWrite('M', rect, 8, xy, 8); }
    for (j = 0; j < rect->h; j++)
        for (i = 0; i < rect->w; i++) {
            int sx = rect->x + i, sy = rect->y + j, dx = x + i, dy = y + j;
            /* Guard BOTH bounds: a negative coord (from a garbage RECT) passes "< VRAM_W" and would
             * fault on s_vram. PSX masks off-VRAM coords into the framebuffer rather than faulting;
             * skipping the pixel is the safe equivalent. */
            if (sx >= 0 && sy >= 0 && dx >= 0 && dy >= 0 &&
                sx < VRAM_W && sy < VRAM_H && dx < VRAM_W && dy < VRAM_H)
                vram[dy][dx] = vram[sy][sx];
        }
    HiresMirrorRect(x, y, rect->w, rect->h);   /* keep the hi-res FB in sync (VRAM->VRAM blit) */
    PC_PROFILE_END(PCP_VRAM, profileStart);
    return 0;
}

int ClearImage(RECT *rect, u_char r, u_char g, u_char b) {
    COUNT_TRANSFER(3);
    PcProfileTime profileStart = PC_PROFILE_START();
    GPU_ACCESS(rect, 2);
    { unsigned char rgb[3]; rgb[0] = r; rgb[1] = g; rgb[2] = b; TrcWrite('C', rect, 8, rgb, 3); }
    FillRectRaw(rect->x, rect->y, rect->w, rect->h, r, g, b);
    PC_PROFILE_END(PCP_VRAM, profileStart);
    return 0;
}

/* ---- Ordering Table: the token bridge. An OT slot is a 4-byte u32 (Graphics.ot, include/graphics.h)
 * and cannot hold a host pointer, so a slot/tag stores a 1-based token into this per-frame registry
 * (0 = end of chain). See docs/pc-port/subsystems/gpu.md, "The ordering table and the link-token bridge". */
#define PC_OT_MAX_TOKENS 65536

static void *s_otPtr[PC_OT_MAX_TOKENS];
static unsigned char s_otIsBucket[PC_OT_MAX_TOKENS];
#if defined(VH_VITA_WIDESCREEN) || defined(VH_WIDE_VALIDATE)
static unsigned char s_otWorld[PC_OT_MAX_TOKENS];
#ifdef VH_VITA_60FPS
static unsigned short s_fpsDepth[PC_OT_MAX_TOKENS][4];
static int s_fpsOtSize;
static unsigned s_fpsKey[PC_OT_MAX_TOKENS];
static unsigned char s_fpsCategory[PC_OT_MAX_TOKENS];
static unsigned s_fpsOwner, s_fpsOrdinal, s_fpsObjectCategory;
enum { FPS_OBJECT_SLOTS = 512 };

void PC_FpsObject(unsigned slot, unsigned function, unsigned category) {
    s_fpsOwner = slot && slot < FPS_OBJECT_SLOTS && function < 1024 ?
                 (slot << 20) | (function << 10) : 0;
    s_fpsOrdinal = 0;
    s_fpsObjectCategory = category;
}
#endif
enum { OT_WORLD = 1, OT_PANORAMA = 2, OT_FADE = 3, OT_PORTRAIT = 4 };
#endif
static u32 s_otTokens;      /* highest token minted this frame; 0 = none */
static int s_otOverflowed;  /* latched, so the warning prints once per frame */

#if defined(VH_VITA_GPU) && defined(VH_MULTICORE_V2)
static void VitaRenderJoin(void);
#endif

void PC_OtResetTokens(void) {
#if defined(VH_VITA_GPU) && defined(VH_MULTICORE_V2)
    VitaRenderJoin();
#endif
    s_otTokens = 0;
    s_otOverflowed = 0;
}

/* Mint a token for `p`. On overflow returns 0 (end of chain), which drops the tail of that bucket
 * rather than corrupting memory, and warns once per frame: silently losing primitives would look
 * like a subtle rendering bug. */
u32 PC_OtMint(void *p, int isBucket) {
    if (s_otTokens + 1 >= PC_OT_MAX_TOKENS) {
        if (!s_otOverflowed) {
            fprintf(stderr, "[libgpu] OT token registry full (%d/frame) -- primitives dropped. "
                            "Raise PC_OT_MAX_TOKENS.\n", PC_OT_MAX_TOKENS);
            s_otOverflowed = 1;
        }
        return 0;
    }
    s_otTokens++;
    s_otPtr[s_otTokens] = p;
    s_otIsBucket[s_otTokens] = (unsigned char)isBucket;
#if defined(VH_VITA_WIDESCREEN) || defined(VH_WIDE_VALIDATE)
    s_otWorld[s_otTokens] = 0;
#ifdef VH_VITA_60FPS
    s_fpsDepth[s_otTokens][0] = 0;
    s_fpsKey[s_otTokens] = 0;
    s_fpsCategory[s_otTokens] = 0;
    if (g_pcTargetFps == 60 && !isBucket && s_fpsOwner && s_fpsOrdinal < 1024) {
        s_fpsKey[s_otTokens] = s_fpsOwner | s_fpsOrdinal++;
        s_fpsCategory[s_otTokens] = s_fpsObjectCategory;
    }
#endif
#endif
    return s_otTokens;
}

static void *PC_OtResolve(u32 tok, int *isBucket) {
    if (tok == 0 || tok > s_otTokens) return NULL;   /* 0 = terminator; > = stale/garbage */
    *isBucket = s_otIsBucket[tok];
    return s_otPtr[tok];
}

/* ---- Ordering Table API */

unsigned int *ClearOTag(unsigned int *ot, int n) {
    /* `ot` is a u32[n] array (Graphics.ot); index through a u32* so each slot write is 4 bytes.
     * Thread the whole array into ONE chain (ot[0]->ot[1]->...->ot[n-1]->0): the game inserts at
     * depth-sorted buckets but always walks from ot[0], so every bucket must sit on that path. */
    u32 *slots = (u32 *)ot;
    int i;
    if (n <= 0) return ot;
    /* Frame boundary: ClearOTag is always the head of the ClearOTag -> AddPrim* -> DrawOTag cycle
     * (every call site in src/ pairs it with a DrawOTag), so this is where the token registry resets. */
    PC_OtResetTokens();
#ifdef VH_VITA_60FPS
    s_fpsOtSize = n;
#endif
    for (i = 0; i < n - 1; i++) slots[i] = PC_OtMint(&slots[i + 1], 1);
    slots[n - 1] = 0;   /* token 0 == end of chain */
    return ot;
}

void AddPrim(void *ot, void *p) {
    static unsigned profileCalls;
    PcProfileTime profileStart = PC_PROFILE_DETAIL() && (++profileCalls & 63u) == 0 ? PC_PROFILE_START() : 0;
    /* `ot` points at a u32 OT bucket slot; `p` at a primitive struct whose
     * first word is its tag. Both hold TOKENS, never addresses -- see
     * PC_OtMint. Classic list insert at the head of this bucket. */
    u32 head = ((P_TAG *)ot)->tag;
    ((P_TAG *)p)->tag = head;
    ((P_TAG *)ot)->tag = PC_OtMint(p, 0);
    PC_PROFILE_END(PCP_SUBMIT, profileStart);
}

#if defined(VH_VITA_WIDESCREEN) || defined(VH_WIDE_VALIDATE)
void PC_VitaWideAddWorldPrim(void *bucket, void *packet) {
    AddPrim(bucket, packet);
    u32 token = ((P_TAG *)bucket)->tag;
    if (token) s_otWorld[token] = OT_WORLD;
}

#ifdef VH_VITA_60FPS
void PC_FpsMarkUnit(void *bucket) {
    u32 token = ((P_TAG *)bucket)->tag;
    if (g_pcTargetFps == 60 && token) s_fpsCategory[token] |= PC_FPS_UNIT;
}

void PC_FpsAddTerrainPrim(void *bucket, void *packet, const void *tile, unsigned face) {
    PC_VitaWideAddWorldPrim(bucket, packet);
    u32 token = ((P_TAG *)bucket)->tag;
    if (g_pcTargetFps == 60 && token) {
        /* Tile identity is used only as a key, never dereferenced by the worker. */
        unsigned key = (unsigned)((uintptr_t)tile >> 2) * 16777619u ^ face;
        s_fpsKey[token] = key | 0x80000000u;
        s_fpsCategory[token] = PC_FPS_TERRAIN;
        PC_FpsReadTerrainDepths(s_fpsDepth[token]);
    }
}
#endif

void PC_VitaWideAddPanoramaPrim(void *bucket, void *packet) {
    AddPrim(bucket, packet);
    u32 token = ((P_TAG *)bucket)->tag;
    if (token) s_otWorld[token] = OT_PANORAMA;
}

void PC_VitaWideAddFadePrim(void *bucket, void *packet) {
    AddPrim(bucket, packet);
    u32 token = ((P_TAG *)bucket)->tag;
    if (token) s_otWorld[token] = OT_FADE;
}

void PC_VitaAddPortraitPrim(void *bucket, void *packet) {
    AddPrim(bucket, packet);
    u32 token = ((P_TAG *)bucket)->tag;
    if (token) s_otWorld[token] = OT_PORTRAIT;
}
#endif

/* VRAM snapshot probe: writes the full 1024x512 VRAM as a binary PPM (BGR555 -> RGB888). Triggers:
 * `kill -USR2 <pid>` snaps the current frame (the handler only sets a flag; fopen is not signal-safe),
 * or VH_VRAM_DUMP=N every N frames, capped by VH_VRAM_DUMP_MAX (0 = unlimited), into VH_VRAM_DUMP_DIR. */
static volatile sig_atomic_t s_vramDumpReq = 0;
static volatile sig_atomic_t s_tileLogReq = 0;     /* SIGUSR2 also latches a one-frame prim-list dump */
static unsigned s_tileLogFrame = 0;                /* the frame SIGUSR2 latched (VH_TILELOG) */
static const char *s_vramDumpDir = NULL;

/* Debug (VH_TILELOG=1 + `kill -USR2`): on the latched frame, log every primitive in draw order whose
 * bounding box overlaps a small region (VH_TILELOG_BOX="x0,y0,x1,y1"), so the prim that paints a given
 * pixel is identifiable. SIGUSR2 is POSIX-only; on Windows s_tileLogReq stays 0 and this never fires. */
static void PrimLog(const char *kind, int n, int x0, int y0, int x1, int y1, int x2, int y2, int x3, int y3,
                    int tpage, int clut, int semi, int abr, int r, int g, int b) {
    static int s_pl = -1; static int bx0 = 130, by0 = 95, bx1 = 178, by1 = 140;
    if (s_pl < 0) { const char *e = getenv("VH_TILELOG"); s_pl = e ? 1 : 0;
        const char *bb = getenv("VH_TILELOG_BOX"); if (bb) sscanf(bb, "%d,%d,%d,%d", &bx0, &by0, &bx1, &by1); }
    if (!s_pl || !s_tileLogFrame || s_drawFrame != s_tileLogFrame) return;
    { int xs[4] = {x0,x1,x2,x3}, ys[4] = {y0,y1,y2,y3}, i, mnx=99999, mxx=-99999, mny=99999, mxy=-99999;
      for (i = 0; i < n; i++) { if (xs[i]<mnx)mnx=xs[i]; if (xs[i]>mxx)mxx=xs[i]; if (ys[i]<mny)mny=ys[i]; if (ys[i]>mxy)mxy=ys[i]; }
      if (mxx < bx0 || mnx > bx1 || mxy < by0 || mny > by1) return;   /* no bbox overlap with region */
    }
    { static unsigned ord = 0, ordFrame = 0;
      if (ordFrame != s_drawFrame) { ord = 0; ordFrame = s_drawFrame; }
      fprintf(stderr, "[prim] ord=%u %-4s tpage=0x%04x clut=0x%04x semi=%d abr=%d rgb=(%d,%d,%d) "
              "xy=(%d,%d)(%d,%d)(%d,%d)(%d,%d)\n", ord++, kind, (unsigned)tpage, (unsigned)clut,
              semi, abr, r, g, b, x0, y0, x1, y1, x2, y2, x3, y3);
    }
}
#if defined(SIGUSR2) && !defined(__vita__)   /* on-demand POSIX dump via `kill -USR2 <pid>`.
                  * One signal writes a MATCHED native (vh_vram_900xx) + hires (vh_hires_900xx) pair,
                  * sharing the same frame number in the filename, for native-vs-hires comparison. */
static void PC_VramDumpSignal(int sig) { (void)sig; s_vramDumpReq = 1; g_vhHiresDumpReq = 1; s_tileLogReq = 1; }
#endif

static void PC_WriteVramPpm(int idx) {
    char path[512];
    FILE *f;
    int x, y;
    if (s_vramDumpDir && s_vramDumpDir[0])
        snprintf(path, sizeof(path), "%s/vh_vram_%05d_f%06u.ppm", s_vramDumpDir, idx, s_drawFrame);
    else
        snprintf(path, sizeof(path), "vh_vram_%05d_f%06u.ppm", idx, s_drawFrame);
    f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", VRAM_W, VRAM_H);
    { unsigned short (*vram)[VRAM_W] = PC_GpuVram();
    for (y = 0; y < VRAM_H; y++)
        for (x = 0; x < VRAM_W; x++) {
            int r, g, b;
            UnpackColor(vram[y][x], &r, &g, &b);
            fputc(r, f); fputc(g, f); fputc(b, f);
        }
    }
    fclose(f);
    fprintf(stderr, "[vramdump] wrote %s\n", path);
}

static void PC_MaybeDumpVram(void) {
    static int s_init = 0;
    static int s_interval = 0;
    static int s_max = 2000;
    static int s_frame = 0;
    static int s_dumped = 0;
    if (!s_init) {
        const char *e = getenv("VH_VRAM_DUMP");
        const char *m = getenv("VH_VRAM_DUMP_MAX");
        s_interval = (e && atoi(e) > 0) ? atoi(e) : 0;
        if (m) s_max = atoi(m);            /* <= 0 => UNLIMITED (brute-force every-frame capture) */
        s_vramDumpDir = getenv("VH_VRAM_DUMP_DIR");
#if defined(SIGUSR2) && !defined(__vita__)
        signal(SIGUSR2, PC_VramDumpSignal); /* on-demand trigger, always armed (POSIX only) */
#endif
        if (s_interval > 0)
            fprintf(stderr, "[vramdump] armed: every %d frame(s), max=%s, dir=%s "
                    "(~1.5 MB/frame)\n", s_interval, (s_max > 0) ? "capped" : "UNLIMITED",
                    (s_vramDumpDir && s_vramDumpDir[0]) ? s_vramDumpDir : "cwd");
        s_init = 1;
    }
    if (s_vramDumpReq) { /* on-demand: unlimited, distinct 900xx index range */
        static int s_onDemand = 90000;
        s_vramDumpReq = 0;
        PC_WriteVramPpm(s_onDemand++);
    }
    if (s_interval == 0) return;
    if (s_max > 0 && s_dumped >= s_max) return;   /* s_max <= 0 = unlimited */
    if ((s_frame++ % s_interval) != 0) return;
    PC_WriteVramPpm(s_dumped++);
}

#ifdef VH_VITA_GPU
typedef struct {
    RenderCtx ctx;
    RVert verts[4];
    int page, clut;
    unsigned char r, g, b, textured, semi, abr, tile, type, empty;
    unsigned short patchEnd;
#ifdef VH_VITA_60FPS
    unsigned short depth[4];
    unsigned short bucketDepth;
    unsigned char category;
    unsigned key;
#endif
#ifdef VH_VITA_WIDESCREEN
    unsigned char world;
#endif
#ifdef VH_MULTICORE_V2
    int left, top, right, bottom;
#endif
} VitaDrawCommand;
static VitaDrawCommand s_vitaCommands[4096];

/* Counts span a game tick, which can contain more than one ordering table. */
static unsigned packetCounts[128][VITA_GPU_REASON_COUNT];
static unsigned blendModes[4], blendFallback[4];
static unsigned blendBatchSplits;

void PC_SlowPacketsReset(void) {
    memset(packetCounts, 0, sizeof(packetCounts));
    memset(transfers, 0, sizeof(transfers));
    memset(transferBytes, 0, sizeof(transferBytes));
    memset(blendModes, 0, sizeof(blendModes));
    memset(blendFallback, 0, sizeof(blendFallback));
    blendBatchSplits = 0;
}
void PC_SlowPacketsReport(void) {
    static const char *const reasons[] = {"GPU","dither","wrap","feedback","atlas","capacity","short","submit","state","packet","ABR0","ABR1","ABR2","ABR3",
        "noBlendShader","blendShape","foldedQuad","blendOverlap","empty","localEffects"};
    static const char *const names[] = {"unknown","F4","FT4","SPRT","TILE","DR_MODE"};
    PC_LOG(" load/store/move/clear=%u/%u/%u/%u",transfers[0],transfers[1],transfers[2],transfers[3]);
    PC_LOG(" load/store/move/clearBytes=%u/%u/%u/%u",
           transferBytes[0], transferBytes[1], transferBytes[2], transferBytes[3]);
    PC_LOG(" blendBatchSplits=%u abrGPU=%u/%u/%u/%u abrCPU=%u/%u/%u/%u",
           blendBatchSplits, blendModes[0], blendModes[1], blendModes[2], blendModes[3],
           blendFallback[0], blendFallback[1], blendFallback[2], blendFallback[3]);
    for (unsigned t = 0; t < 128; t++)
        for (unsigned r = 0; r < VITA_GPU_REASON_COUNT; r++)
            if (packetCounts[t][r])
                PC_LOG(" %s(%u)/%s=%u",t<6?names[t]:"unknown",t,reasons[r],packetCounts[t][r]);
}
static void CountRange(int first, int end, VitaGpuResult reason) {
    unsigned used = 0;
    for (int i = first; i < end; i++) {
        const VitaDrawCommand *cmd = &s_vitaCommands[i];
        if (cmd->empty) { packetCounts[cmd->type][VITA_GPU_EMPTY]++; continue; }
        used++;
        packetCounts[cmd->type][reason]++;
        if (cmd->semi) {
            unsigned *counts = reason == VITA_GPU_OK ? blendModes : blendFallback;
            counts[cmd->abr]++;
        }
    }
    if (reason != VITA_GPU_OK) PC_VitaGpuSoftware(reason,used);
}

static int VitaPatchBounds(int from, int to, RECT *patch, int requireStable, const RECT *clip) {
    int left = clip->x + clip->w, top = clip->y + clip->h;
    int right = clip->x, bottom = clip->y;
    for (int i = from; i < to; i++) {
        const VitaDrawCommand *c = &s_vitaCommands[i];
        if (c->empty) continue;
        if (requireStable && c->textured && !PC_VitaGpuStableSource(c->page, c->clut)) return 0;
#ifdef VH_MULTICORE_V2
        if (c->left < left) left = c->left;
        if (c->top < top) top = c->top;
        if (c->right > right) right = c->right;
        if (c->bottom > bottom) bottom = c->bottom;
#else
        for (int j = 0; j < 4; j++) {
            int x = c->verts[j].x + c->ctx.ofsX;
            int y = c->verts[j].y + c->ctx.ofsY;
            /* Include a pixel on either side for the DDA's edge rounding. */
            if (x - 1 < left) left = x - 1;
            if (x + 2 > right) right = x + 2;
            if (y - 1 < top) top = y - 1;
            if (y + 2 > bottom) bottom = y + 2;
        }
#endif
    }
    if (left < clip->x) left = clip->x;
    if (top < clip->y) top = clip->y;
    if (right > clip->x + clip->w) right = clip->x + clip->w;
    if (bottom > clip->y + clip->h) bottom = clip->y + clip->h;
    *patch = (RECT){left, top, right - left, bottom - top};
    return 1;
}

static void DrawVitaCpuRangeWithCenter(int from, int to, const RECT *densePatch) {
    RECT patch;
    int patched = 0;
    if (from == to) return;
    unsigned drawn = 0;
    for (int i = from; i < to; i++) drawn += !s_vitaCommands[i].empty;
    if (!drawn) return;
    PC_VitaGpuSoftwareDraw(drawn);
    if (densePatch) patch = *densePatch;
    else VitaPatchBounds(from, to, &patch, 0, &s_drawEnv.clip);
    if (patch.w <= 0 || patch.h <= 0) return;
    /* Dense planning already proved every source is outside the draw pages. */
    if (!densePatch) {
        for (int i = from; i < to; i++) {
            const VitaDrawCommand *c = &s_vitaCommands[i];
            if (c->empty) continue;
            if (c->textured && !PC_VitaGpuStableSource(c->page, c->clut) &&
                !PC_VitaGpuResolveTexture(&c->ctx, c->verts, c->page, c->clut)) {
                GPU_ACCESS(NULL, 0); /* a wrapped VRAM footprint requires the full resolve */
                break;
            }
        }
    }
#ifdef VH_VITA_WIDESCREEN
    if (densePatch) PC_VitaGpuDensePatchBounds(&s_drawEnv.clip, &patch);
#endif
    patched = PC_VitaGpuPatchBegin(&s_drawEnv.clip, &patch);
    if (!patched) GPU_ACCESS(&s_drawEnv.clip, 1);
    for (int i = from; i < to; i++) {
        const VitaDrawCommand *c = &s_vitaCommands[i];
        if (c->empty) continue;
        const RVert *v = c->verts;
        PcProfileTime timer = c->semi ? PC_PROFILE_START() : 0;
        if (c->tile)
            FillRect(&c->ctx, v[0].x, v[0].y, v[1].x - v[0].x, v[2].y - v[0].y, c->r, c->g, c->b);
        else
            FillQuad(&c->ctx, v[0], v[1], v[2], v[3], c->r, c->g, c->b,
                     c->textured, c->page, c->clut, c->semi, c->abr);
        PC_PROFILE_END(PCP_GXM_TRANSLUCENT, timer);
    }
    if (patched) PC_VitaGpuPatchEnd(&patch);
#ifdef VH_VITA_WIDESCREEN
    if (densePatch) PC_VitaGpuDensePatchCenter(&s_drawEnv.clip);
#endif
}

static void DrawVitaCpuRange(int from, int to) {
    DrawVitaCpuRangeWithCenter(from, to, 0);
}

static int ProjectedQuadIsDegenerate(const RVert v[4]) {
    int64_t dx = (int64_t)v[2].x - v[1].x, dy = (int64_t)v[2].y - v[1].y;
    return dx * (v[0].y - v[1].y) == dy * (v[0].x - v[1].x) &&
           dx * (v[3].y - v[1].y) == dy * (v[3].x - v[1].x);
}

/* Small ordered patches trade one mapped framebuffer round trip for several
 * blend scenes. Leave isolated draws and heavy pixel workloads on GXM. */
static void PlanEffectPatches(int count, unsigned translucent, int policy, const RECT *clip) {
    const int minEffects = policy == 2 ? 5 : 3;
    const int maxMembers = policy ? 112 : 64;
    const int maxPrimitivePixels = policy ? 2048 : 1024;
    const int maxPatchPixels = policy == 1 ? 12288 : policy == 2 ? 8192 : 4096;
    if (translucent < (unsigned)minEffects) return;
    static int policyEnabled = -1;
    if (policyEnabled < 0) {
        const char *setting = getenv("VH_GXM_EFFECT_PATCHES");
        policyEnabled = !setting || strcmp(setting, "0") != 0;
    }
    if (!policyEnabled) return;
    for (int first = 0; first < count;) {
        const VitaDrawCommand *head = &s_vitaCommands[first];
        if (head->empty || !head->textured || !head->semi) { first++; continue; }
        int lastSemi = first, effects = 0, pixels = 0, bridge = 0;
        RECT bounds = {0,0,0,0};
        int end = first;
        for (; end < count && end - first < maxMembers; end++) {
            const VitaDrawCommand *cmd = &s_vitaCommands[end];
            if (cmd->empty) continue;
            const int isEffect = cmd->textured && cmd->semi;
            if (!isEffect && ++bridge > 2) break;
            RECT box;
            if (!VitaPatchBounds(end, end + 1, &box, 1, clip)) break;
            if (box.w > 0 && box.h > 0) {
                int area = box.w * box.h;
                if (area > maxPrimitivePixels || pixels + area > maxPatchPixels) break;
                int right = box.x + box.w, bottom = box.y + box.h;
                if (bounds.w) {
                    if (bounds.x + bounds.w > right) right = bounds.x + bounds.w;
                    if (bounds.y + bounds.h > bottom) bottom = bounds.y + bounds.h;
                    if (bounds.x < box.x) box.x = bounds.x;
                    if (bounds.y < box.y) box.y = bounds.y;
                }
                bounds = (RECT){box.x, box.y, right - box.x, bottom - box.y};
                if (bounds.w * bounds.h > maxPatchPixels) break;
                pixels += area;
            }
            if (isEffect) {
                effects++;
                lastSemi = end + 1;
                bridge = 0;
            }
        }
        /* D keeps a larger patch only if its packet density can amortize
         * the destination sync and CPU traffic. B uses the larger area cap. */
        if (effects >= minEffects && bounds.w > 0 &&
            (policy != 2 || (bounds.w * bounds.h + pixels) <= effects * 768)) {
            s_vitaCommands[first].patchEnd = lastSemi;
            first = lastSemi;
        } else {
            first++;
        }
    }
}

#ifdef VH_VITA_WIDESCREEN
/* Opt-in experiment for effect-heavy and source-stable ordering tables.
 * Execute their exact native raster in one mapped patch instead of
 * bouncing between many native/HD scenes and local fallback patches. */
static int DenseEffectPatch(int count, unsigned translucent, RECT *patch, const RECT *clip) {
    static int enabled = -1;
    if (enabled < 0) {
        const char *setting = getenv("VH_GXM_DENSE_EFFECT_PATCH");
        enabled = setting && !strcmp(setting, "1");
    }
    if (!enabled || count < 128 || count > 1024 || translucent < 24) return 0;
    if (!VitaPatchBounds(0, count, patch, 1, clip) || patch->w <= 0 || patch->h <= 0) return 0;
    s_vitaCommands[0].patchEnd = count;
    return 1;
}
#endif
typedef struct {
    unsigned token;
    RenderCtx ctx;
    int page, abr, count, patchesReady, dense;
    RECT densePatch;
#ifdef VH_VITA_60FPS
    int patchInWorker, patchPolicy;
#endif
    unsigned translucent;
    VitaGpuResult result;
} VitaDrawPlan;

static VitaDrawPlan VitaPlan(unsigned token, const DRAWENV *env, int dither) {
    return (VitaDrawPlan){.token = token, .page = s_drawModeTPage, .abr = s_drawModeAbr,
        .ctx = {
            .clipX = env->clip.x, .clipY = env->clip.y,
            .clipW = env->clip.w, .clipH = env->clip.h, .scale = 1,
            .ofsX = env->ofs[0], .ofsY = env->ofs[1], .dither = dither,
            .twMaskX = s_twMaskX, .twMaskY = s_twMaskY, .twOffX = s_twOffX, .twOffY = s_twOffY
        }
    };
}

/* Resolve packets into an ordered geometry list. No VRAM or GXM access. */
static VitaGpuResult DecodeVitaDraw(VitaDrawPlan *plan) {
    unsigned token = plan->token;
    int page = plan->page, abr = plan->abr;
    int steps = 0, count = 0;
    unsigned translucent = 0;
    RenderCtx ctx = plan->ctx;
#ifdef VH_VITA_60FPS
    int bucketIndex = 0;
#endif
    while (token) {
        int bucket = 0, textured = 0, texture = page, clut = 0, semi, tile = 0;
        P_TAG *tag = PC_OtResolve(token, &bucket);
        RVert verts[4];
        if (!tag || ++steps >= PC_OT_MAX_TOKENS) return VITA_GPU_PACKET;
#ifdef VH_VITA_WIDESCREEN
        int world = s_otWorld[token];
#endif
#ifdef VH_VITA_60FPS
        const unsigned short *depth = s_fpsDepth[token];
        unsigned key = s_fpsKey[token], category = s_fpsCategory[token];
        bucketIndex += bucket;
#endif
        token = tag->tag;
        if (bucket) continue;
        semi = PC_GPU_IS_SEMI(tag) != 0;
        switch (PC_GPU_PRIM_TYPE(tag)) {
        case PC_GPU_PRIM_DR_MODE: {
            const DR_MODE *m = (const DR_MODE *)tag;
            unsigned tw = tag->r0 | ((unsigned)tag->g0 << 8) | ((unsigned)tag->b0 << 16);
            page = m->tpage;
            abr = (page >> 5) & 3;
            ctx.dither = (tw >> 22) & 1;
            if (tw & 0x800000u) {
                ctx.twMaskX = tw & 31; ctx.twMaskY = (tw >> 5) & 31;
                ctx.twOffX = (tw >> 10) & 31; ctx.twOffY = (tw >> 15) & 31;
            }
            continue;
        }
        case PC_GPU_PRIM_POLY_F4: {
            const POLY_F4 *q = (const POLY_F4 *)tag;
            verts[0] = (RVert){q->x0, q->y0, 0, 0}; verts[1] = (RVert){q->x1, q->y1, 0, 0};
            verts[2] = (RVert){q->x2, q->y2, 0, 0}; verts[3] = (RVert){q->x3, q->y3, 0, 0};
            break;
        }
        case PC_GPU_PRIM_POLY_FT4: {
            const POLY_FT4 *q = (const POLY_FT4 *)tag;
            verts[0] = (RVert){q->x0, q->y0, q->u0, q->v0};
            verts[1] = (RVert){q->x1, q->y1, q->u1, q->v1};
            verts[2] = (RVert){q->x2, q->y2, q->u2, q->v2};
            verts[3] = (RVert){q->x3, q->y3, q->u3, q->v3};
            textured = 1;
            texture = q->tpage;
            clut = q->clut;
            break;
        }
        case PC_GPU_PRIM_SPRT: {
            const SPRT *q = (const SPRT *)tag;
            if (q->w < 0 || q->h < 0) return VITA_GPU_PACKET;
            verts[0] = (RVert){q->x0, q->y0, q->u0, q->v0};
            verts[1] = (RVert){q->x0 + q->w, q->y0, q->u0 + q->w, q->v0};
            verts[2] = (RVert){q->x0, q->y0 + q->h, q->u0, q->v0 + q->h};
            verts[3] = (RVert){q->x0 + q->w, q->y0 + q->h, q->u0 + q->w, q->v0 + q->h};
            textured = 1;
            clut = q->clut;
            break;
        }
        case PC_GPU_PRIM_TILE: {
            const TILE *q = (const TILE *)tag;
            if (q->w < 0 || q->h < 0) return VITA_GPU_PACKET;
            verts[0] = (RVert){q->x0, q->y0, 0, 0};
            verts[1] = (RVert){q->x0 + q->w, q->y0, 0, 0};
            verts[2] = (RVert){q->x0, q->y0 + q->h, 0, 0};
            verts[3] = (RVert){q->x0 + q->w, q->y0 + q->h, 0, 0};
            tile = 1;
            semi = 0;
            break;
        }
        default: return VITA_GPU_PACKET;
        }
        if (count >= (int)(sizeof(s_vitaCommands) / sizeof(*s_vitaCommands))) return VITA_GPU_CAPACITY;
        s_vitaCommands[count] = (VitaDrawCommand){
            .type = PC_GPU_PRIM_TYPE(tag), .ctx = ctx, .page = texture, .clut = clut, .r = tag->r0, .g = tag->g0, .b = tag->b0,
            .textured = textured, .semi = semi, .tile = tile,
            .empty = textured && semi && ProjectedQuadIsDegenerate(verts),
            .abr = textured ? ((texture >> 5) & 3) : abr
        };
        if (tile) s_vitaCommands[count].ctx.dither = 0; /* FillRect ignores dithering. */
#ifdef VH_VITA_WIDESCREEN
        s_vitaCommands[count].world = world;
#endif
#ifdef VH_VITA_60FPS
        s_vitaCommands[count].key = key;
        s_vitaCommands[count].category = category;
        if (g_pcTargetFps == 60 && world == OT_WORLD) {
            if (depth[0]) memcpy(s_vitaCommands[count].depth, depth, sizeof(s_vitaCommands[count].depth));
            s_vitaCommands[count].bucketDepth = 4 * SDL_max(0, s_fpsOtSize - bucketIndex + 5);
        }
#endif
        translucent += textured && semi && !s_vitaCommands[count].empty;
#ifdef VH_MULTICORE_V2
        VitaDrawCommand *cmd = &s_vitaCommands[count];
        cmd->left = verts[0].x + ctx.ofsX - 1;
        cmd->top = verts[0].y + ctx.ofsY - 1;
        cmd->right = cmd->left + 3;
        cmd->bottom = cmd->top + 3;
        /* Include the DDA edge rounding margin used by VitaPatchBounds. */
        for (int i = 1; i < 4; ++i) {
            int x = verts[i].x + ctx.ofsX, y = verts[i].y + ctx.ofsY;
            if (x - 1 < cmd->left) cmd->left = x - 1;
            if (y - 1 < cmd->top) cmd->top = y - 1;
            if (x + 2 > cmd->right) cmd->right = x + 2;
            if (y + 2 > cmd->bottom) cmd->bottom = y + 2;
        }
#endif
        memcpy(s_vitaCommands[count++].verts, verts, sizeof(verts));
    }
    plan->ctx = ctx;
    plan->page = page;
    plan->abr = abr;
    plan->count = count;
    plan->translucent = translucent;
    return VITA_GPU_OK;
}

static void PrepareDrawPatches(VitaDrawPlan *plan, int policy) {
    /* The worker builds the upcoming page before PutDrawEnv changes the
     * main thread's active page. Keep patch bounds in the job's own clip. */
    const RECT clip = {plan->ctx.clipX, plan->ctx.clipY, plan->ctx.clipW, plan->ctx.clipH};
#ifdef VH_VITA_WIDESCREEN
    plan->dense = DenseEffectPatch(plan->count, plan->translucent, &plan->densePatch, &clip);
#endif
    if (!plan->dense) PlanEffectPatches(plan->count, plan->translucent, policy, &clip);
    plan->patchesReady = 1;
}

#ifdef VH_MULTICORE_V2
#ifdef VH_VITA_60FPS
static void FpsPrepareCommands(int budgeted);
#endif
static struct {
    SDL_Thread *thread;
    SDL_sem *request, *done;
    VitaDrawPlan input, plan;
    int tried, pending, stop;
#ifdef VH_VITA_60FPS
    int midpoint;
#endif
    unsigned jobs, ready;
    Uint64 work, dispatch, wait, frequency;
    int threadId;
} s_renderPrep;

static int VitaRenderWorker(void *unused) {
    (void)unused;
#ifdef __vita__
    s_renderPrep.threadId = sceKernelGetThreadId();
#endif
    for (;;) {
        SDL_SemWait(s_renderPrep.request);
        if (s_renderPrep.stop) return 0;
#ifdef VH_VITA_60FPS
        if (s_renderPrep.midpoint) {
            FpsPrepareCommands(0);
            SDL_SemPost(s_renderPrep.done);
            continue;
        }
#endif
        Uint64 start = SDL_GetPerformanceCounter();
        s_renderPrep.plan = s_renderPrep.input;
        s_renderPrep.plan.result = DecodeVitaDraw(&s_renderPrep.plan);
#ifdef VH_VITA_60FPS
        if (s_renderPrep.plan.result == VITA_GPU_OK && s_renderPrep.plan.patchInWorker)
            PrepareDrawPatches(&s_renderPrep.plan, s_renderPrep.plan.patchPolicy);
#endif
        s_renderPrep.work += SDL_GetPerformanceCounter() - start;
        SDL_SemPost(s_renderPrep.done);
    }
}

static void VitaRenderJoin(void) {
    if (!s_renderPrep.pending) return;
    Uint64 start = SDL_GetPerformanceCounter();
    if (SDL_SemTryWait(s_renderPrep.done) == 0) s_renderPrep.ready++;
    else SDL_SemWait(s_renderPrep.done);
    s_renderPrep.wait += SDL_GetPerformanceCounter() - start;
    s_renderPrep.pending = 0;
}

static void VitaRenderShutdown(void) {
    if (s_renderPrep.thread) {
        VitaRenderJoin();
#ifdef VH_VITA_60FPS
        if (s_renderPrep.midpoint) SDL_SemWait(s_renderPrep.done);
#endif
        s_renderPrep.stop = 1;
        SDL_SemPost(s_renderPrep.request);
        SDL_WaitThread(s_renderPrep.thread, NULL);
        s_renderPrep.thread = NULL;
    }
    if (s_renderPrep.request) SDL_DestroySemaphore(s_renderPrep.request);
    if (s_renderPrep.done) SDL_DestroySemaphore(s_renderPrep.done);
    s_renderPrep.request = s_renderPrep.done = NULL;
}

static void VitaRenderDispatch(VitaDrawPlan plan) {
    if (!s_renderPrep.tried) {
        s_renderPrep.tried = 1;
        const char *setting = getenv("VH_RENDER_WORKER");
        if (!setting || strcmp(setting, "1")) return;
        s_renderPrep.frequency = SDL_GetPerformanceFrequency();
        s_renderPrep.request = SDL_CreateSemaphore(0);
        s_renderPrep.done = SDL_CreateSemaphore(0);
        if (s_renderPrep.request && s_renderPrep.done)
            s_renderPrep.thread = SDL_CreateThread(VitaRenderWorker, "VH OT decode", NULL);
        if (!s_renderPrep.thread || atexit(VitaRenderShutdown)) VitaRenderShutdown();
        PC_LOG("[render-worker] enabled=%d\n", s_renderPrep.thread != NULL);
    }
    if (!s_renderPrep.thread || s_renderPrep.pending) return;
#ifdef VH_VITA_60FPS
    if (!PC_FpsCanCapture()) return;
    plan.patchInWorker = g_pcTargetFps == 60 && !TrcBenchActive() && !TrcReplaying() && !TrcRecording();
    plan.patchPolicy = TrcPatchPolicy();
#endif
    Uint64 start = SDL_GetPerformanceCounter();
    s_renderPrep.input = plan;
    s_renderPrep.pending = 1;
    s_renderPrep.jobs++;
    SDL_SemPost(s_renderPrep.request);
    s_renderPrep.dispatch += SDL_GetPerformanceCounter() - start;
}

/* The engine lends its completed OT from the end of packet construction
 * through VSync. It joins before either path consumes or reuses packets. */
void PC_VitaPrepareOT(const unsigned int *ot, const DRAWENV *env) {
    if (PC_VitaGpuEnabled())
        VitaRenderDispatch(VitaPlan(((const P_TAG *)ot)->tag, env, env->dtd != 0));
}

#ifdef __vita__
void PC_VitaRenderWorkerReport(int report) {
    static uint64_t previousRun;
    if (!s_renderPrep.thread || s_renderPrep.pending) return;
    double us = 1000000.0 / s_renderPrep.frequency;
    SceKernelThreadInfo info = {.size = sizeof(info)};
    int ok = s_renderPrep.threadId && !sceKernelGetThreadInfo(s_renderPrep.threadId, &info);
    if (report)
        PC_LOG("[render-worker] jobs=%u readyAtJoin=%u jobUs=%.0f dispatchUs=%.0f joinUs=%.0f "
               "overlapEstimateUs=%.0f cpuOk=%d lastCore=%d runDelta=%llu\n",
               s_renderPrep.jobs, s_renderPrep.ready, us * s_renderPrep.work, us * s_renderPrep.dispatch,
               us * s_renderPrep.wait,
               us * ((double)s_renderPrep.work - s_renderPrep.dispatch - s_renderPrep.wait),
               ok, ok ? info.lastExecutedCpuId : -1,
               (unsigned long long)(ok && previousRun ? info.runClocks - previousRun : 0));
    if (ok) previousRun = info.runClocks;
    s_renderPrep.jobs = s_renderPrep.ready = 0;
    s_renderPrep.work = s_renderPrep.dispatch = s_renderPrep.wait = 0;
}
#endif
#endif

/* GPU runs and software ranges execute in OT order against coherent VRAM. */
static VitaGpuResult StageVitaCommand(const VitaDrawCommand *c, const RenderCtx *ctx) {
#ifdef VH_VITA_WIDESCREEN
    if (c->world == OT_PORTRAIT && c->textured && !c->semi)
        return PC_VitaGpuPortrait(ctx, c->verts, c->r, c->g, c->b, c->page, c->clut);
    if (c->world == OT_PANORAMA && c->textured && !c->semi && !TrcRecording() && !TrcReplaying())
        return PC_VitaGpuPanorama(ctx, c->verts, c->r, c->g, c->b, c->page, c->clut);
#endif
    return PC_VitaGpuQuad(ctx, c->verts, c->r, c->g, c->b, c->textured, c->page, c->clut, c->semi, c->abr);
}

#ifdef VH_VITA_WIDESCREEN
static VitaGpuResult StageWideCommand(const VitaDrawCommand *c, int shift) {
    if (c->world != OT_FADE && !PC_VitaWideHitsWing(c->left + 1 - c->ctx.clipX + shift, c->top + 1 - c->ctx.clipY,
                            c->right - 2 - c->ctx.clipX + shift, c->bottom - 2 - c->ctx.clipY))
        return VITA_GPU_OK;
    if (c->textured && !PC_VitaGpuStableSource(c->page, c->clut))
        return VITA_GPU_FEEDBACK;
    RenderCtx ctx = c->ctx;
    ctx.ofsX += shift;
    const RVert *v = c->verts;
    RVert fade[4];
    if (c->world == OT_FADE) {
        if (c->textured || v[0].x != 0 || v[2].x != 0 || v[1].x != 320 || v[3].x != 320 ||
            v[0].y != 0 || v[1].y != 0 || v[2].y != 240 || v[3].y != 240)
            return VITA_GPU_STATE;
        memcpy(fade, v, sizeof(fade));
        fade[0].x = fade[2].x = -54;
        fade[1].x = fade[3].x = 374;
        v = fade;
    }
    VitaGpuResult result = PC_VitaWideQueue(&ctx, v, c->r, c->g, c->b, c->textured,
                                            c->page, c->clut, c->semi, c->abr,
                                            c->world == OT_PANORAMA && c->textured && !c->semi);
    return result == VITA_GPU_EMPTY ? VITA_GPU_OK : result;
}

static VitaGpuResult StageWideCommands(int count) {
    for (int i = 0; i < count; ++i) {
        const VitaDrawCommand *c = &s_vitaCommands[i];
        /* Native clipping can mark a valid wing quad empty. */
        if (!c->world || c->world == OT_PORTRAIT) continue;
        VitaGpuResult result = StageWideCommand(c, 0);
        if (result == VITA_GPU_OK && c->world == OT_PANORAMA && PC_VitaWidePanoramaFirst(c->verts[0].x))
            result = StageWideCommand(c, -128);
        if (result != VITA_GPU_OK) return result;
    }
    return VITA_GPU_OK;
}
#endif

#ifdef VH_VITA_60FPS
enum { FPS_MATCH_SLOTS = 8192, FPS_MATCH_AMBIGUOUS = 0x8000 };
/* Keep the ordered older packets and index newer packets by object/emit slot.
 * The saved copy is independent of the next OT worker's output. */
static struct {
    VitaDrawCommand commands[SDL_arraysize(s_vitaCommands)];
    unsigned short match[FPS_MATCH_SLOTS];
    unsigned short emits[FPS_OBJECT_SLOTS];
    int count, panorama;
} s_fpsCommands[2];

static unsigned FpsHash(unsigned hash, unsigned value) {
    return (hash ^ value) * 16777619u;
}

static unsigned FpsMatchSlot(int page, unsigned key) {
    unsigned slot = ((key ^ (key >> 16)) * 2654435761u) >> 19;
    unsigned index;
    while ((index = s_fpsCommands[page].match[slot] & ~FPS_MATCH_AMBIGUOUS) &&
           s_fpsCommands[page].commands[index - 1].key != key)
        slot = (slot + 1) & (FPS_MATCH_SLOTS - 1);
    return slot;
}

static int FpsOpaqueCover(const VitaDrawCommand *c) {
    if (c->textured || c->semi || c->empty) return 0;
    const RVert *v = c->verts;
    int x = c->ctx.ofsX - c->ctx.clipX, y = c->ctx.ofsY - c->ctx.clipY;
    return c->ctx.clipW == 320 && c->ctx.clipH == 240 &&
           v[0].x == v[2].x && v[1].x == v[3].x &&
           v[0].y == v[1].y && v[2].y == v[3].y &&
           v[0].x + x <= 0 && v[1].x + x >= 320 &&
           v[0].y + y <= 0 && v[2].y + y >= 240;
}

unsigned PC_FpsSaveCommands(int page, int count, int capture) {
    if (capture) {
        memcpy(s_fpsCommands[page].commands, s_vitaCommands, count * sizeof(*s_vitaCommands));
        memset(s_fpsCommands[page].match, 0, sizeof(s_fpsCommands[page].match));
        memset(s_fpsCommands[page].emits, 0, sizeof(s_fpsCommands[page].emits));
        s_fpsCommands[page].count = count;
        s_fpsCommands[page].panorama = 0;
    }
    unsigned hash = 2166136261u;
    for (int i = 0; i < count; ++i) {
        const VitaDrawCommand *c = &s_vitaCommands[i];
        if (capture && c->world == OT_PANORAMA) s_fpsCommands[page].panorama++;
        if (capture && c->key) {
            if (!(c->category & PC_FPS_TERRAIN)) {
                unsigned slot = c->key >> 20, ordinal = (c->key & 1023) + 1;
                if (s_fpsCommands[page].emits[slot] < ordinal) s_fpsCommands[page].emits[slot] = ordinal;
            }
            if (c->world != OT_PANORAMA) {
                unsigned short *index = &s_fpsCommands[page].match[FpsMatchSlot(page, c->key)];
                if (*index) *index |= FPS_MATCH_AMBIGUOUS;
                else *index = i + 1;
            }
        }
        if (c->empty) continue;
        if (FpsOpaqueCover(c)) hash = 2166136261u;
        hash = FpsHash(hash, c->type | c->semi << 8 | c->abr << 9 | c->world << 12);
        hash = FpsHash(hash, c->r | c->g << 8 | c->b << 16);
        hash = FpsHash(hash, (unsigned)c->page | (unsigned)c->clut << 16);
        hash = FpsHash(hash, c->ctx.twMaskX | c->ctx.twMaskY << 5 | c->ctx.twOffX << 10 |
                            c->ctx.twOffY << 15 | c->ctx.dither << 20);
        for (int j = 0; j < 4; ++j) {
            const RVert *v = &c->verts[j];
            hash = FpsHash(hash, ((unsigned)(v->x + c->ctx.ofsX - c->ctx.clipX) & 0xffffu) |
                                (unsigned)(v->y + c->ctx.ofsY - c->ctx.clipY) << 16);
            hash = FpsHash(hash, (unsigned)v->u | (unsigned)v->v << 16);
        }
    }
    return hash;
}

static int FpsSameMaterial(const VitaDrawCommand *a, const VitaDrawCommand *b) {
    if (a->page != b->page || a->clut != b->clut) return 0;
    for (int i = 0; i < 4; ++i)
        if (a->verts[i].u != b->verts[i].u || a->verts[i].v != b->verts[i].v) return 0;
    return 1;
}

static int64_t FpsArea(RVert a, RVert b, RVert c) {
    return (int64_t)(b.x - a.x) * (c.y - a.y) - (int64_t)(b.y - a.y) * (c.x - a.x);
}

static unsigned FpsMatchCommand(int older, int newer, const VitaDrawCommand *a,
                                RVert v[4], int rgb[3], int *matched) {
    if (!a->key || a->world == OT_PANORAMA) return 0;
    if (!(a->category & PC_FPS_TERRAIN)) {
        unsigned slot = a->key >> 20;
        if (s_fpsCommands[older].emits[slot] != s_fpsCommands[newer].emits[slot]) return 0;
    }
    unsigned index = s_fpsCommands[newer].match[FpsMatchSlot(newer, a->key)];
    if (!index || (index & FPS_MATCH_AMBIGUOUS) ||
        (s_fpsCommands[older].match[FpsMatchSlot(older, a->key)] & FPS_MATCH_AMBIGUOUS)) return 0;
    const VitaDrawCommand *b = &s_fpsCommands[newer].commands[index - 1];
    if (b->empty || a->type != b->type || a->world != b->world || a->semi != b->semi ||
        a->abr != b->abr || a->category != b->category) return 0;
    int cel = a->textured && !FpsSameMaterial(a, b);
    if (cel && !(a->category & PC_FPS_UNIT)) return 0;
    int offsetX = b->ctx.ofsX - b->ctx.clipX - (a->ctx.ofsX - a->ctx.clipX);
    int offsetY = b->ctx.ofsY - b->ctx.clipY - (a->ctx.ofsY - a->ctx.clipY);
    int dx = 0, dy = 0, distinct = 0;
    for (int i = 0; i < 4; ++i) {
        int x = b->verts[i].x + offsetX - a->verts[i].x;
        int y = b->verts[i].y + offsetY - a->verts[i].y;
        if (abs(x) > 96 || abs(y) > 96) return 0;
        dx += x;
        dy += y;
    }
    for (int i = 0; i < 4; ++i) {
        int x = cel ? a->verts[i].x + dx / 4 : b->verts[i].x + offsetX;
        int y = cel ? a->verts[i].y + dy / 4 : b->verts[i].y + offsetY;
        v[i].x = PC_FpsHalfStep(a->verts[i].x, x);
        v[i].y = PC_FpsHalfStep(a->verts[i].y, y);
        distinct |= abs(x - a->verts[i].x) >= 2 || abs(y - a->verts[i].y) >= 2;
    }
    /* Keep folds that exist in both originals, while avoiding a tween that
     * invents a new fold or flips the packet because emissions changed. */
    for (int i = 0; i < 2; ++i) {
        int64_t start = FpsArea(a->verts[i], a->verts[i+1], a->verts[i+2]);
        int64_t finish = FpsArea(b->verts[i], b->verts[i+1], b->verts[i+2]);
        int64_t middle = FpsArea(v[i], v[i+1], v[i+2]);
        if (!cel && ((start > 0 && (finish <= 0 || middle <= 0)) ||
                     (start < 0 && (finish >= 0 || middle >= 0)))) {
            memcpy(v, a->verts, sizeof(a->verts));
            return 0;
        }
    }
    if (!a->textured) {
        const int next[] = {b->r, b->g, b->b};
        for (int i = 0; i < 3; ++i) {
            int mid = PC_FpsHalfStep(rgb[i], next[i]);
            distinct |= (mid >> 3) != (rgb[i] >> 3) && (mid >> 3) != (next[i] >> 3);
            rgb[i] = mid;
        }
    }
    *matched = 1;
    if (!distinct) {
        memcpy(v, a->verts, sizeof(a->verts));
        rgb[0] = a->r; rgb[1] = a->g; rgb[2] = a->b;
        return 0;
    }
    unsigned feature = a->category ? a->category : a->world == OT_WORLD || a->semi ? PC_FPS_EFFECT : PC_FPS_UI;
    return feature | (cel ? PC_FPS_CEL : 0);
}

static int FpsProjectCommand(const VitaDrawCommand *c, const PcFpsProjection *projection, RVert v[4]) {
    float x, y;
    int distinct = 0;
    if (c->depth[0]) {
        for (int i = 0; i < 4; ++i) {
            if (!PC_FpsMidpoint(projection, v[i].x, v[i].y, c->depth[i], &x, &y)) return -1;
            v[i].x = SDL_lroundf(x);
            v[i].y = SDL_lroundf(y);
            distinct |= SDL_fabsf(x - c->verts[i].x) >= 1.0f || SDL_fabsf(y - c->verts[i].y) >= 1.0f;
        }
    } else {
        float cx = (v[0].x + v[1].x + v[2].x + v[3].x) * 0.25f;
        float cy = (v[0].y + v[1].y + v[2].y + v[3].y) * 0.25f;
        if (!PC_FpsMidpoint(projection, cx, cy, c->bucketDepth, &x, &y)) return -1;
        int dx = SDL_lroundf(x - cx), dy = SDL_lroundf(y - cy);
        for (int i = 0; i < 4; ++i) { v[i].x += dx; v[i].y += dy; }
        distinct = SDL_fabsf(x - cx) >= 1.0f || SDL_fabsf(y - cy) >= 1.0f;
    }
    return distinct;
}

typedef struct {
    RVert verts[4];
    unsigned short command;
    unsigned char r, g, b, clip, repeat;
} FpsPreparedPacket;

static struct {
    FpsPreparedPacket packets[SDL_arraysize(s_vitaCommands)];
    PcFpsProjection projection;
    unsigned generation, motion, workUs;
    int older, newer, wide, yaw, pitch, project, count;
    VitaGpuResult result;
} s_fpsPrepared;

static VitaGpuResult FpsBuildPrepared(int budgeted) {
    int backdrop = 0, first = 0, terrainHeld = 0, count = 0;
    unsigned motion = 0;
    const int older = s_fpsPrepared.older, newer = s_fpsPrepared.newer, wide = s_fpsPrepared.wide;
    const PcFpsProjection *projection = s_fpsPrepared.project ? &s_fpsPrepared.projection : NULL;
    const int yaw = s_fpsPrepared.yaw, pitch = s_fpsPrepared.pitch;
    if (!wide) {
        for (int i = s_fpsCommands[older].count - 1; i >= 0; --i) {
            if (!FpsOpaqueCover(&s_fpsCommands[older].commands[i])) continue;
            first = i;
            backdrop = 1;
            break;
        }
    }
    if (!backdrop && s_fpsCommands[older].panorama == 0) return VITA_GPU_FPS_BACKDROP;
    for (int i = first; i < s_fpsCommands[older].count; ++i) {
        if (budgeted && !(i & 31) && PC_FpsOutOfTime()) return VITA_GPU_STATE;
        const VitaDrawCommand *c = &s_fpsCommands[older].commands[i];
        const RenderCtx *ctx = &c->ctx;
        int world = c->world == OT_WORLD, pano = c->world == OT_PANORAMA, fade = c->world == OT_FADE;
        int left = c->left - ctx->clipX, right = c->right - ctx->clipX;
        int top = c->top - ctx->clipY, bottom = c->bottom - ctx->clipY;
        int margin = world || pano ? 96 : 16;
        if (c->empty || right <= -margin || left >= 320 + margin ||
            bottom <= -margin || top >= 240 + margin) continue;
        RVert v[4];
        memcpy(v, c->verts, sizeof(v));
        int rgb[3] = {c->r, c->g, c->b};
        int matched = 0;
        unsigned changed = FpsMatchCommand(older, newer, c, v, rgb, &matched);
        if (!matched && world && projection) {
            int moved = FpsProjectCommand(c, projection, v);
            if (moved < 0) {
                if (c->depth[0] && right > -53 && left < 373 && bottom > 0 && top < 240 && ++terrainHeld > 8)
                    return VITA_GPU_STATE;
                memcpy(v, c->verts, sizeof(v));
            } else if (moved) changed = PC_FPS_CAMERA | (c->depth[0] ? PC_FPS_TERRAIN : c->category);
        }
        if (pano) {
            backdrop = 1;
            for (int j = 0; j < 4; ++j) {
                v[j].x -= yaw / 32;
                v[j].y -= pitch / 64;
            }
            if (yaw / 32 || pitch / 64) changed = PC_FPS_CAMERA;
        }
        if (fade && wide) {
            if (c->textured || v[0].x != 0 || v[2].x != 0 || v[1].x != 320 || v[3].x != 320 ||
                v[0].y != 0 || v[1].y != 0 || v[2].y != 240 || v[3].y != 240) return VITA_GPU_PACKET;
            v[0].x = v[2].x = -54;
            v[1].x = v[3].x = 374;
        }
        int clip = 0;
        if (wide && !world && !pano && !fade) {
            int offset = ctx->ofsX - ctx->clipX;
            for (int j = 0; j < 4; ++j)
                clip |= v[j].x + offset < 0 || v[j].x + offset > 320;
        }
        FpsPreparedPacket *packet = &s_fpsPrepared.packets[count++];
        memcpy(packet->verts, v, sizeof(v));
        packet->command = i;
        packet->r = rgb[0]; packet->g = rgb[1]; packet->b = rgb[2];
        packet->clip = clip;
        packet->repeat = pano && wide && PC_VitaWidePanoramaFirst(c->verts[0].x);
        int wing = wide && (world || pano || fade) ? 53 : 0;
        if (changed && right > -wing && left < 320 + wing && bottom > 0 && top < 240 &&
            (FpsArea(v[0], v[1], v[2]) || FpsArea(v[1], v[2], v[3])))
            motion |= changed | (c->semi ? PC_FPS_BLEND : 0);
    }
    s_fpsPrepared.count = count;
    s_fpsPrepared.motion = motion;
    return !backdrop ? VITA_GPU_FPS_BACKDROP : motion ? VITA_GPU_OK : VITA_GPU_EMPTY;
}

static void FpsPrepareCommands(int budgeted) {
    Uint64 start = SDL_GetPerformanceCounter();
    s_fpsPrepared.motion = 0;
    s_fpsPrepared.result = FpsBuildPrepared(budgeted);
    s_fpsPrepared.workUs = (SDL_GetPerformanceCounter() - start) * 1000000 / SDL_GetPerformanceFrequency();
}

int PC_FpsCanCapture(void) {
    if (!s_renderPrep.midpoint) return 1;
    if (SDL_SemTryWait(s_renderPrep.done) != 0) return 0;
    s_renderPrep.midpoint = 0;
    return 1;
}

static void FpsSetJob(int older, int newer, unsigned generation, const PcFpsProjection *projection,
                      int yaw, int pitch, int wide) {
    s_fpsPrepared.older = older;
    s_fpsPrepared.newer = newer;
    s_fpsPrepared.generation = generation;
    s_fpsPrepared.yaw = yaw;
    s_fpsPrepared.pitch = pitch;
    s_fpsPrepared.wide = wide;
    s_fpsPrepared.project = projection != NULL;
    if (projection) s_fpsPrepared.projection = *projection;
}

void PC_FpsPrepareAsync(int older, int newer, unsigned generation, const PcFpsProjection *projection,
                        int yaw, int pitch, int wide) {
    if (!s_renderPrep.thread || s_renderPrep.pending || !PC_FpsCanCapture()) return;
    FpsSetJob(older, newer, generation, projection, yaw, pitch, wide);
    s_renderPrep.midpoint = 1;
    SDL_SemPost(s_renderPrep.request);
}

int PC_FpsReady(int older, int newer, unsigned generation, const PcFpsProjection *projection,
                int yaw, int pitch, int wide, VitaGpuResult *result, unsigned *motion, unsigned *workUs) {
    if (!PC_FpsCanCapture()) return 0;
    if (s_fpsPrepared.generation != generation || s_fpsPrepared.older != older ||
        s_fpsPrepared.newer != newer || s_fpsPrepared.wide != wide) {
        FpsSetJob(older, newer, generation, projection, yaw, pitch, wide);
        FpsPrepareCommands(1);
    }
    *result = s_fpsPrepared.result;
    *motion = s_fpsPrepared.motion;
    *workUs = s_fpsPrepared.workUs;
    return 1;
}

VitaGpuResult PC_FpsStagePrepared(void) {
    for (int i = 0; i < s_fpsPrepared.count; ++i) {
        if (!(i & 15) && PC_FpsOutOfTime()) return VITA_GPU_STATE;
        const FpsPreparedPacket *p = &s_fpsPrepared.packets[i];
        const VitaDrawCommand *c = &s_fpsCommands[s_fpsPrepared.older].commands[p->command];
        int pano = c->world == OT_PANORAMA;
        VitaGpuResult result = PC_FpsQueue(&c->ctx, p->verts, c->verts, p->r, p->g, p->b,
                                          c->textured, c->page, c->clut, c->semi, c->abr,
                                          pano, c->world == OT_PORTRAIT, p->clip);
        if (result != VITA_GPU_OK && result != VITA_GPU_EMPTY) return result;
        if (!p->repeat) continue;
        RVert verts[4];
        memcpy(verts, p->verts, sizeof(verts));
        for (int j = 0; j < 4; ++j) verts[j].x -= WIDE_PANORAMA_PERIOD;
        result = PC_FpsQueue(&c->ctx, verts, c->verts, c->r, c->g, c->b,
                             c->textured, c->page, c->clut, c->semi, c->abr, 1, 0, 0);
        if (result != VITA_GPU_OK && result != VITA_GPU_EMPTY) return result;
    }
    return VITA_GPU_OK;
}
#endif

static VitaGpuResult TryVitaDraw(unsigned int token) {
    PcProfileTime core = PC_PROFILE_START();
    const int benchmark = TrcHardwareReplay();
    VitaDrawPlan plan = VitaPlan(token, &s_drawEnv, s_drawModeDither);
    int useGpu = !HiresActive() && (!TrcReplaying() || benchmark);
#ifdef VH_MULTICORE_V2
    if (useGpu && PC_VitaGpuEnabled()) VitaRenderDispatch(plan);
#endif
    useGpu = useGpu && PC_VitaGpuBegin(&s_drawEnv.clip);
    PcProfileTime decode = PC_PROFILE_START();
#ifdef VH_MULTICORE_V2
    if (s_renderPrep.pending) {
        VitaRenderJoin();
        const VitaDrawPlan *input = &s_renderPrep.input;
        if (input->token == token && input->page == plan.page && input->abr == plan.abr &&
            memcmp(&input->ctx, &plan.ctx, sizeof(plan.ctx)) == 0)
            plan = s_renderPrep.plan;
        else if (useGpu) plan.result = DecodeVitaDraw(&plan);
    } else
#endif
    if (useGpu) plan.result = DecodeVitaDraw(&plan);
    if (!useGpu || plan.result != VITA_GPU_OK) {
        PC_PROFILE_END(PCP_OT_DECODE, decode);
        PC_PROFILE_END(PCP_GXM_DRAW_CORE, core);
        return useGpu ? plan.result : VITA_GPU_STATE;
    }
    int count = plan.count;
#ifdef VH_VITA_60FPS
    PC_FpsCaptureDraw(&s_drawEnv.clip, count);
#endif
    if (!plan.patchesReady) PrepareDrawPatches(&plan, TrcPatchPolicy());
    int dense = plan.dense;
#ifdef VH_VITA_WIDESCREEN
    if (dense) PC_VitaGpuDenseEffectPatch();
#endif
    PC_PROFILE_END(PCP_OT_DECODE, decode);
    /* Defer adjacent software work until the next actual GPU submission.
     * Atlas staging can run ahead because it excludes writes to this draw page. */
    int cpuFirst = 0;
    for (int first = 0; first < count;) {
        if (benchmark && PC_VitaGpuBenchFailed()) return VITA_GPU_SUBMIT;
        int end = first, staged = 0, stagedFirst = first;
        if (s_vitaCommands[first].patchEnd) {
            end = s_vitaCommands[first].patchEnd;
            RECT combined;
            if (cpuFirst < first &&
                (!VitaPatchBounds(cpuFirst, end, &combined, 1, &s_drawEnv.clip) ||
                 (combined.w > 0 && combined.h > 0 && combined.w * combined.h > (TrcPatchPolicy() ? 8192 : 4096)))) {
                DrawVitaCpuRange(cpuFirst, first);
                cpuFirst = first;
            }
            CountRange(first, end, VITA_GPU_EFFECT_PATCH);
            first = end;
            continue;
        }
        VitaGpuResult reason = VITA_GPU_OK;
        if (first && !PC_VitaGpuBegin(&s_drawEnv.clip)) {
            if (benchmark && PC_VitaGpuBenchFailed()) return VITA_GPU_SUBMIT;
            CountRange(first,count,VITA_GPU_STATE);
            DrawVitaCpuRange(cpuFirst, count);
            cpuFirst = count;
            break;
        }
        PcProfileTime opaqueStage = PC_PROFILE_START();
        for (; end < count && !s_vitaCommands[end].patchEnd; end++) {
            const VitaDrawCommand *c = &s_vitaCommands[end];
            if (c->empty) continue;
            if (benchmark) PC_VitaGpuBenchBatch(c->type);
            reason = StageVitaCommand(c, &c->ctx);
            if (reason == VITA_GPU_EMPTY) { s_vitaCommands[end].empty = 1; continue; }
            if (reason != VITA_GPU_OK) break;
            if (!staged) stagedFirst = end;
            staged++;
        }
        PC_PROFILE_END(PCP_OT_STAGE, opaqueStage);
        if (first == end && reason >= VITA_GPU_ABR0 && reason <= VITA_GPU_ABR3) {
            PcProfileTime blendStage = PC_PROFILE_START();
            for (; end < count && !s_vitaCommands[end].patchEnd; end++) {
                const VitaDrawCommand *c = &s_vitaCommands[end];
                if (c->empty) continue;
                if (!c->semi) break;
                if (benchmark) PC_VitaGpuBenchBatch(c->type);
                reason = PC_VitaGpuBlendQuad(&c->ctx, c->verts, c->r, c->g, c->b,
                                            c->textured, c->page, c->clut, c->abr);
                if (reason == VITA_GPU_EMPTY) { s_vitaCommands[end].empty = 1; continue; }
                if (reason != VITA_GPU_OK) break;
                if (!staged) stagedFirst = end;
                staged++;
            }
            PC_PROFILE_END(PCP_OT_STAGE, blendStage);
            if (end > first && reason == VITA_GPU_BLEND_OVERLAP) blendBatchSplits++;
        }
        /* Favor GPU submission when this would start a new CPU range.
         * Extending an already pending, very small patch can avoid two
         * transfers and a GPU batch without resolving a large draw region. */
        if (end > first && !staged) {
            CountRange(first, end, VITA_GPU_OK);
            if (cpuFirst == first) cpuFirst = end;
            first = end;
            continue;
        }
        if (benchmark && PC_VitaGpuBenchFailed()) return VITA_GPU_SUBMIT;
        RECT patch;
        int mergeCpu = cpuFirst < first && end > first && end < count &&
            end - first <= 4 && VitaPatchBounds(cpuFirst, end, &patch, 1, &s_drawEnv.clip) &&
            (patch.w <= 0 || patch.h <= 0 || patch.w * patch.h <= 256);
        if (end > first && !mergeCpu) {
            DrawVitaCpuRange(cpuFirst, first);
            if (benchmark) {
                if (PC_VitaGpuBenchFailed()) return VITA_GPU_SUBMIT;
                PC_VitaGpuBenchBatch(s_vitaCommands[stagedFirst].type);
            }
            cpuFirst = first;
            if (PC_VitaGpuSubmit()) { CountRange(first,end,VITA_GPU_OK); cpuFirst = end; }
            else {
                if (benchmark && PC_VitaGpuBenchFailed()) return VITA_GPU_SUBMIT;
                CountRange(first,end,VITA_GPU_SUBMIT);
            }
        } else if (mergeCpu) {
            CountRange(first,end,VITA_GPU_SHORT);
        }
        if (end == first) {
            CountRange(first,first+1,reason);
            end++;
        }
        first = end;
    }
    DrawVitaCpuRangeWithCenter(cpuFirst, count, dense ? &plan.densePatch : NULL);
    PC_PROFILE_END(PCP_GXM_DRAW_CORE, core);
#ifdef VH_VITA_WIDESCREEN
    if (PC_VitaWideBegin(&s_drawEnv.clip)) {
        VitaGpuResult result = StageWideCommands(count);
        if (result == VITA_GPU_ATLAS && PC_VitaWideRetry())
            result = StageWideCommands(count);
        PC_VitaWideEnd(result);
    }
#endif
    s_drawModeTPage = plan.page; s_drawModeAbr = plan.abr; s_drawModeDither = plan.ctx.dither;
    s_twMaskX = plan.ctx.twMaskX; s_twMaskY = plan.ctx.twMaskY;
    s_twOffX = plan.ctx.twOffX; s_twOffY = plan.ctx.twOffY;
    return VITA_GPU_OK;
}
#endif

#ifdef VH_WIDE_VALIDATE
enum { HOST_WIDE_STRIDE = WIDE_WIDTH + 2 };
static unsigned short s_hostWide[2][WIDE_HEIGHT][HOST_WIDE_STRIDE];
static unsigned s_hostQuads, s_hostAttempts, s_hostFrames;
static unsigned s_hostBlendQuads, s_hostFades, s_hostPageBlends[2], s_hostPageFades[2];
static unsigned s_hostFadeFlags, s_hostPageFadeFlags[2];
static unsigned s_hostScope, s_hostPageScope[2], s_hostPageQuads[2];
static const char *s_hostWideDir;
static const char *s_hostScene, *s_hostPageScene[2];
static int s_hostWideActive, s_hostDrawPage, s_hostScale = 2, s_hostBaseline;
static uint64_t s_hostStart, s_hostTimes, s_hostDigest = 14695981039346656037ULL;
static unsigned s_hostSamples;
static unsigned short s_hostVramCheck[VRAM_H][VRAM_W];
static int s_hostCheckNative;
static FILE *s_hostAtlasTrace;
static FILE *s_hostPortraitTrace;
static const char *s_hostPortraitDir;
static unsigned s_hostPortraitFrame, s_hostPortraitFirst;
static int s_hostPortraitSample, s_hostPortraitX, s_hostPortraitY;

static void HostPortraitPacket(const RenderCtx *ctx, const POLY_FT4 *q, const RVert v[4], int semi) {
    if (!s_hostPortraitTrace) return;
    fprintf(s_hostPortraitTrace, "%u %u %u %d %d %d", s_hostPortraitFrame, q->tpage, q->clut,
            semi, ctx->ofsX, ctx->ofsY - s_drawEnv.clip.y);
    for (int i = 0; i < 4; i++)
        fprintf(s_hostPortraitTrace, " %d %d %d %d", v[i].x, v[i].y, v[i].u, v[i].v);
    fputc('\n', s_hostPortraitTrace);
    if (abs(v[1].x - v[0].x) < 40) {
        if (!s_hostPortraitFirst) s_hostPortraitFirst = s_hostPortraitFrame;
    } else if (!s_hostPortraitSample) {
        s_hostPortraitX = SDL_min(v[0].x, v[1].x) + ctx->ofsX;
        s_hostPortraitY = v[0].y + ctx->ofsY - s_drawEnv.clip.y;
        s_hostPortraitSample = 1;
    }
}

static void HostPortraitCapture(void) {
    if (!s_hostPortraitSample || !s_hostPortraitFirst ||
        s_hostPortraitFrame - s_hostPortraitFirst >= 48) return;
    int x = s_hostPortraitX, y = s_hostPortraitY;
    if (x < 0 || y < 0 || x + 48 > 320 || y + 48 > 240 ||
        s_drawEnv.clip.w != 320 || s_drawEnv.clip.h != 240) return;
    size_t bytes;
    const unsigned short *hires = PC_GpuHiresBytes(&bytes);
    for (int scale = 1; scale <= 2; scale++) {
        int row0 = (s_drawEnv.clip.y + y) * scale;
        int pitch = VRAM_W * scale, size = 48 * scale;
        if (scale == 2 && (!hires || bytes < (size_t)(row0 + size) * pitch * sizeof(*hires)))
            return;
        const unsigned short *src = scale == 1 ? &PC_GpuVram()[row0][x] :
                                    hires + row0 * pitch + x * scale;
        char path[1024];
        int n = snprintf(path, sizeof(path), "%s/portrait-%04u-%dx.ppm",
                         s_hostPortraitDir, s_hostPortraitFrame, scale);
        if (n < 0 || n >= sizeof(path)) return;
        FILE *f = fopen(path, "wb");
        if (!f) { perror(path); return; }
        fprintf(f, "P6\n%d %d\n255\n", size, size);
        for (int row = 0; row < size; row++)
            for (int col = 0; col < size; col++)
                for (int c = 0; c < 3; c++) {
                    unsigned v = (src[row * pitch + col] >> (5 * c)) & 31;
                    fputc((v << 3) | (v >> 2), f);
                }
        fclose(f);
    }
}

static void HostAtlasTrace(char pass, const RenderCtx *ctx, const POLY_FT4 *q, const RVert v[4], int semi) {
    if (!s_hostAtlasTrace) return;
    int u0 = 255, u1 = 0, v0 = 255, v1 = 0;
    int affine = v[1].x <= v[0].x || v[2].y <= v[0].y || v[0].x != v[2].x ||
        v[1].x != v[3].x || v[0].y != v[1].y || v[2].y != v[3].y ||
        v[0].u != v[2].u || v[1].u != v[3].u || v[0].v != v[1].v || v[2].v != v[3].v ||
        (v[1].u != v[0].u && abs(v[1].u - v[0].u) != v[1].x - v[0].x) ||
        (v[2].v != v[0].v && abs(v[2].v - v[0].v) != v[2].y - v[0].y);
    if (affine) {
        const RVert tri[2][3] = {{v[0],v[1],v[2]}, {v[1],v[2],v[3]}};
        for (int t = 0; t < 2; t++) {
            long long uv[3][2];
            if (!PC_RasterTriangleUv(tri[t], uv)) continue;
            for (int i = 0; i < 3; i++) {
                long long u = uv[i][0], v = uv[i][1];
                if (u < 0 || v < 0 || u >= 256 * PC_RASTER_UV_ONE || v >= 256 * PC_RASTER_UV_ONE) return;
                u /= PC_RASTER_UV_ONE; v /= PC_RASTER_UV_ONE;
                if (u < u0) u0 = u;
                if (u > u1) u1 = u;
                if (v < v0) v0 = v;
                if (v > v1) v1 = v;
            }
        }
    } else {
        for (int i = 0; i < 4; i++) {
            if (v[i].u < u0) u0 = v[i].u;
            if (v[i].u > u1) u1 = v[i].u;
            if (v[i].v < v0) v0 = v[i].v;
            if (v[i].v > v1) v1 = v[i].v;
        }
    }
    if (u0 > u1 || v0 > v1) return;
    unsigned window = ((unsigned)ctx->twMaskX << 24) | ((unsigned)ctx->twMaskY << 16) |
                      ((unsigned)(ctx->twMaskX & ctx->twOffX) << 8) | (ctx->twMaskY & ctx->twOffY);
    fprintf(s_hostAtlasTrace, "%c %u %u %u %u %d %d %d %d %d\n",
            pass, q->tpage & 0x19fu, q->clut, q->r0 | (q->g0 << 8) | (q->b0 << 16),
            window, semi, u0, v0, u1 - u0 + 1, v1 - v0 + 1);
}

static void HostWideStart(int scale) {
    static int traceReady;
    if (!traceReady) {
        traceReady = 1;
        const char *path = getenv("VH_WIDE_VALIDATE_ATLAS");
        if (path) {
            s_hostAtlasTrace = fopen(path, "w");
            if (!s_hostAtlasTrace) { perror(path); abort(); }
        }
        s_hostPortraitDir = getenv("VH_WIDE_VALIDATE_PORTRAITS");
        if (s_hostPortraitDir) {
            char portraitPath[1024];
            int n = snprintf(portraitPath, sizeof(portraitPath), "%s/packets.txt", s_hostPortraitDir);
            if (n < 0 || n >= sizeof(portraitPath)) abort();
            s_hostPortraitTrace = fopen(portraitPath, "w");
            if (!s_hostPortraitTrace) { perror(portraitPath); abort(); }
        }
    }
    s_hostPortraitFrame++;
    s_hostPortraitSample = 0;
    PcWideFrame frame = PC_WideTakeFrame();
    const char *wideScale = getenv("VH_WIDE_SCALE");
    const char *bench = getenv("VH_WIDE_VALIDATE_BENCH");
    s_hostBaseline = bench && !strcmp(bench, "4:3");
    s_hostScale = wideScale && !strcmp(wideScale, "1") ? 1 : 2;
    if (s_hostScope != frame.scope) s_hostPageScope[0] = s_hostPageScope[1] = 0;
    s_hostScope = frame.scope;
    s_hostScene = frame.scene;
    s_hostWideDir = getenv("VH_WIDE_VALIDATE_DIR");
    s_hostWideActive = frame.scope && s_hostWideDir && scale == 2 &&
                       !TrcRecording() && !TrcReplaying() &&
                       s_drawEnv.clip.x == 0 && s_drawEnv.clip.w == 320 && s_drawEnv.clip.h == 240 &&
                       (s_drawEnv.clip.y == 16 || s_drawEnv.clip.y == 272);
    s_hostStart = bench && s_hostWideActive && s_hostSamples < 120 ? SDL_GetPerformanceCounter() : 0;
    if (s_hostBaseline) s_hostWideActive = 0;
    if (!s_hostWideActive) return;
    s_hostDrawPage = s_drawEnv.clip.y == 272;
    s_hostPageScope[s_hostDrawPage] = 0;
    s_hostAttempts++;
    if (s_hostAtlasTrace) fputs("F\n", s_hostAtlasTrace);
    s_hostCheckNative = s_hostAttempts == 121 && getenv("VH_WIDE_VALIDATE_VERIFY_NATIVE");
    s_hostQuads = s_hostBlendQuads = s_hostFades = s_hostFadeFlags = 0;
    memset(s_hostWide[s_hostDrawPage], 0, sizeof(s_hostWide[0]));
}

static RenderCtx HostWideContext(const RenderCtx *native) {
    RenderCtx wide = *native;
    int wing = PC_VitaWideWingPixels(s_hostScale);
    int pad = (wing + s_hostScale - 1) / s_hostScale;
    wide.ofsX += pad - s_drawEnv.clip.x;
    wide.ofsY -= s_drawEnv.clip.y;
    wide.clipX = wide.clipY = 0;
    wide.clipW = 320 + 2 * pad;
    wide.clipH = WIDE_HEIGHT / 2;
    wide.scale = s_hostScale;
    wide.target = 2;
    PC_WideValidateTarget(&s_hostWide[s_hostDrawPage][0][0], HOST_WIDE_STRIDE);
    return wide;
}

static void HostWideQuad(const RenderCtx *native, const POLY_FT4 *q,
                         RVert a, RVert b, RVert c, RVert d, int semi) {
    int left = a.x, right = a.x, top = a.y, bottom = a.y;
    RVert v[] = {b, c, d};
    for (int i = 0; i < 3; i++) {
        if (v[i].x < left) left = v[i].x;
        if (v[i].x > right) right = v[i].x;
        if (v[i].y < top) top = v[i].y;
        if (v[i].y > bottom) bottom = v[i].y;
    }
    if (!PC_VitaWideHitsWing(left + native->ofsX - s_drawEnv.clip.x,
                            top + native->ofsY - s_drawEnv.clip.y,
                            right + native->ofsX - s_drawEnv.clip.x,
                            bottom + native->ofsY - s_drawEnv.clip.y)) return;
    const RVert projected[] = {a,b,c,d};
    HostAtlasTrace('W', native, q, projected, semi);
    RenderCtx wide = HostWideContext(native);
    if (s_hostCheckNative) memcpy(s_hostVramCheck, PC_GpuVram(), sizeof(s_hostVramCheck));
    FillQuad(&wide, a, b, c, d, q->r0, q->g0, q->b0, 1, q->tpage, q->clut, semi, (q->tpage >> 5) & 3);
    if (s_hostCheckNative && memcmp(s_hostVramCheck, PC_GpuVram(), sizeof(s_hostVramCheck))) {
        PC_LOG("[wide-desktop] wing raster modified native VRAM\n");
        abort();
    }
    s_hostQuads++;
    s_hostBlendQuads += semi != 0;
}

static void HostWideCapture(void) {
    if (s_hostStart) {
        s_hostTimes += SDL_GetPerformanceCounter() - s_hostStart;
        unsigned short (*native)[VRAM_W] = PC_GpuVram();
        for (int y = s_drawEnv.clip.y; y < s_drawEnv.clip.y + 240; y += 8)
            for (int x = 0; x < 320; x += 8)
                s_hostDigest = (s_hostDigest ^ native[y][x]) * 1099511628211ULL;
        if (++s_hostSamples == 120)
            PC_LOG("[wide-desktop-bench] mode=%s frames=%u rasterMsPerFrame=%.3f sampledNative=%016llx\n",
                   s_hostBaseline ? "4:3" : "wide", s_hostSamples,
                   1000.0 * s_hostTimes / (s_hostSamples * (double)SDL_GetPerformanceFrequency()),
                   (unsigned long long)s_hostDigest);
    }
    if (!s_hostWideActive) return;
    if (s_hostCheckNative)
        PC_LOG("[wide-desktop] native VRAM unchanged after each of %u wing quads\n", s_hostQuads);
    if (s_hostQuads) {
        s_hostPageScope[s_hostDrawPage] = s_hostScope;
        s_hostPageQuads[s_hostDrawPage] = s_hostQuads;
        s_hostPageBlends[s_hostDrawPage] = s_hostBlendQuads;
        s_hostPageFades[s_hostDrawPage] = s_hostFades;
        s_hostPageFadeFlags[s_hostDrawPage] = s_hostFadeFlags;
        s_hostPageScene[s_hostDrawPage] = s_hostScene;
    }
    if (s_dispEnv.disp.x || s_dispEnv.disp.w != 320 || s_dispEnv.disp.h != 240 ||
        (s_dispEnv.disp.y != 16 && s_dispEnv.disp.y != 272)) return;
    int page = s_dispEnv.disp.y == 272;
    if (s_hostPageScope[page] != s_hostScope) return;
    unsigned frame = ++s_hostFrames;
    static const char *captured[12];
    static unsigned sceneFrames[12];
    const char *scene = s_hostPageScene[page];
    int slot = 0;
    while (slot < 12 && captured[slot] && strcmp(captured[slot], scene)) slot++;
    int firstClass = slot < 12 && !captured[slot];
    if (firstClass) captured[slot] = scene;
    int classSample = slot < 12 && ++sceneFrames[slot] == 32;
    static int blendCapture;
    static unsigned capturedFadeFlags;
    unsigned newFadeFlags = s_hostPageFadeFlags[page] & ~capturedFadeFlags;
    capturedFadeFlags |= newFadeFlags;
    int firstBlend = !blendCapture && s_hostPageBlends[page] && !s_hostPageFades[page];
    if (firstBlend) blendCapture = 1;
    if (!firstClass && !classSample && !firstBlend && !newFadeFlags &&
        frame != 1 && frame != 8 && frame != 24 && frame != 48 && frame != 72 &&
        frame != 96 && frame != 144 && frame != 240 && frame != 320)
        return;
    int height = 240 * s_hostScale, coreWidth = 320 * s_hostScale;
    int wing = PC_VitaWideWingPixels(s_hostScale), stride = VRAM_W * s_hostScale;
    const unsigned short *center = PC_GpuVram()[s_dispEnv.disp.y];
    if (s_hostScale == 2) {
        size_t bytes;
        center = PC_GpuHiresBytes(&bytes);
        if (!center || bytes < (size_t)(s_dispEnv.disp.y * 2 + height) * stride * sizeof(*center)) return;
        center += (size_t)s_dispEnv.disp.y * 2 * stride;
    }
    for (int wide = 0; wide <= 1; wide++) {
        int width = coreWidth + (wide ? 2 * wing : 0);
        char path[1024];
        int n = snprintf(path, sizeof(path), "%s/frame-%03u-%s.ppm", s_hostWideDir, frame, wide ? "wide" : "native");
        if (n < 0 || n >= sizeof(path)) return;
        FILE *f = fopen(path, "wb");
        if (!f) { perror(path); return; }
        fprintf(f, "P6\n%d %d\n255\n", width, height);
        unsigned char row[WIDE_WIDTH * 3];
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                int cx = x - (wide ? wing : 0);
                unsigned short pixel = cx >= 0 && cx < coreWidth ? center[(size_t)y * stride + cx] :
                                       s_hostWide[page][y][x + (s_hostScale == 2)];
                for (int c = 0; c < 3; c++) {
                    unsigned value = (pixel >> (5 * c)) & 31;
                    row[x * 3 + c] = (value << 3) | (value >> 2);
                }
            }
            fwrite(row, 3, width, f);
        }
        fclose(f);
    }
    PC_LOG("[wide-desktop] OT=%u captures=%u attempts=%u wingQuads=%u translucent=%u fades=%u additiveFlash=%u color=%u class=%s\n",
           s_drawFrame, frame, s_hostAttempts, s_hostPageQuads[page], s_hostPageBlends[page], s_hostPageFades[page],
           s_hostPageFadeFlags[page] & 1, s_hostPageFadeFlags[page] >> 1, scene);
}
#endif

void DrawOTag(unsigned int *p) {
    PcProfileTime profileStart = PC_PROFILE_START();
    /* VH_GPU_PRIM_LOG=1: dump anomalous primitives (SetSemiTrans 0x80 bit set, or a code that decodes
     * to an unrecognized type), e.g. effect polys that call SetSemiTrans without SetPolyFT4. Env read once. */
    static int s_primLog = -1;
    u32 nextTok = ((P_TAG *)p)->tag;
    unsigned long walkSteps = 0;   /* fail-soft cycle guard -- see the cap check at the loop tail */
    int hiScale = PC_GpuGetInternalScale(); /* >1 => also rasterize each prim into the hi-res buffer at Sx */
    static int s_rtTime = -1; static clock_t s_rtAccum = 0; static unsigned s_rtFrames = 0; clock_t s_rtStart = 0;
    TrcInit();
    s_drawFrame++;
    if (s_tileLogReq) { s_tileLogFrame = s_drawFrame; s_tileLogReq = 0; }
    HiresEnsure();                           /* self-gated: allocates when scale > 1 OR a langpack
                                              * ships localized backgrounds (shadow pass at 1x) */
    HiresFrameReset();                       /* reset the per-frame hi-res display list */
    if (s_rtTime < 0) s_rtTime = getenv("VH_RASTER_TIME") ? 1 : 0;
    if (s_rtTime) s_rtStart = clock();
    if (s_primLog < 0) s_primLog = getenv("VH_GPU_PRIM_LOG") ? 1 : 0;
#ifdef VH_WIDE_VALIDATE
    HostWideStart(hiScale);
#endif
#ifdef VH_VITA_GPU
    PC_VitaGpuFrameStart();
#ifdef VH_VITA_WIDESCREEN
    PC_VitaWideFrame(&s_drawEnv.clip);
#endif
    VitaGpuResult vitaFallback = TryVitaDraw(nextTok);
    if (TrcHardwareReplay() && PC_VitaGpuBenchFailed()) return;
    if (vitaFallback == VITA_GPU_OK) {
        if (TrcRecording()) {
            /* A successful native walk validated the list above. Capture raw
             * packets in original OT order, before the next VRAM mutation. */
            for (u32 token = nextTok; token;) {
                int bucket = 0;
                P_TAG *tag = PC_OtResolve(token, &bucket);
                if (!tag) break;
                if (!bucket) TrcPrim(PC_GPU_PRIM_TYPE(tag), tag);
                token = tag->tag;
            }
            TrcFrameEnd();
        }
        unsigned short (*vram)[VRAM_W] = PC_GpuVramRaw();
        PC_VitaGpuFrameEnd();
        PC_PROFILE_END(PCP_DRAW, profileStart);
        if (TrcBenchActive()) return;
        PC_GpuPresent(&vram[0][0], VRAM_W, VRAM_H,
                      s_dispEnv.disp.x, s_dispEnv.disp.y, s_dispEnv.disp.w, s_dispEnv.disp.h);
        return;
    }
    /* Native raster commands may sample the other display buffer. */
#ifdef VH_VITA_WIDESCREEN
    PC_VitaWideNativeFallback(&s_drawEnv.clip, vitaFallback);
#endif
    GPU_ACCESS(NULL, 0);
    GPU_ACCESS(&s_drawEnv.clip, 1);
#endif
    while (nextTok) {
        int isBucket = 0;
        void *cur = PC_OtResolve(nextTok, &isBucket);
        u32 rawTagOfCur;
        if (cur == NULL) {
            /* A non-zero link that does not resolve means a RAW POINTER was written into a tag instead
             * of a minted token (only AddPrim/ClearOTag may link). Breaking here silently drops every
             * primitive further down the chain, so warn once rather than fail quietly. */
            static int warned = 0;
            if (!warned) {
                fprintf(stderr, "[libgpu] OT walk aborted: link %u is not a valid token "
                                "(raw pointer written to a tag?). Everything after this point in "
                                "the ordering table is being DROPPED.\n", nextTok);
                warned = 1;
            }
            break;
        }
        rawTagOfCur = ((P_TAG *)cur)->tag;

        if (!isBucket) {
            int type = PC_GPU_PRIM_TYPE((P_TAG *)cur);
            int semi = PC_GPU_IS_SEMI((P_TAG *)cur) ? 1 : 0;
#ifdef VH_VITA_GPU
            if (type != PC_GPU_PRIM_DR_MODE) {
                packetCounts[(unsigned)type & 127][vitaFallback]++; PC_VitaGpuSoftware(vitaFallback, 1);
                PC_VitaGpuSoftwareDraw(1);
            }
#endif

            TrcPrim(type, cur);                    /* trace record: raw struct bytes, walk order */

            if (s_primLog) {
                /* Log every semi-transparent prim + any unrecognized type, with blend mode (abr) and
                 * UVs -- so a wrong effect instance and a correct one both appear and can be diffed.
                 * (u0/v0/tpage are only meaningful for textured types; harmless raw dump otherwise.) */
                if (semi || type < 1 || type > 5) {
                    unsigned char code = getcode((P_TAG *)cur);
                    POLY_FT4 *q = (POLY_FT4 *)cur;
                    int abr = ((unsigned)q->tpage >> 5) & 3;
                    int tp = ((unsigned)q->tpage >> 7) & 3;
                    /* STP scan: which of the 16 CLUT entries carry bit15 (per-pixel semi-transparency).
                     * A textured semi poly only blends where the texel's STP is set; mask 0 = draws opaque.
                     * Reads raw VRAM (bit15 intact), unlike the RGB PPM dump. */
                    int clutX = ((unsigned)q->clut & 0x3f) * 16;
                    int clutY = ((unsigned)q->clut >> 6) & 0x1ff;
                    unsigned stp = 0; int i;
                    unsigned short (*vram)[VRAM_W] = PC_GpuVram();
                    for (i = 0; i < 16; i++)
                        if (vram[clutY][clutX + i] & 0x8000) stp |= (1u << i);
                    fprintf(stderr,
                        "[gpuprim] f=%u code=0x%02x type=%d semi=%d abr=%d tp=%d tpage=0x%04x clut=0x%04x "
                        "uv0=(%u,%u) xy=(%d,%d)-(%d,%d) rgb=(%d,%d,%d) clutStp=0x%04x tw=mask(%d,%d)off(%d,%d)\n",
                        s_drawFrame, code, type, semi, abr, tp, (unsigned)q->tpage, (unsigned)q->clut,
                        q->u0, q->v0, q->x0, q->y0, q->x2, q->y2, q->r0, q->g0, q->b0, stp,
                        s_twMaskX, s_twMaskY, s_twOffX, s_twOffY);
                }
            }

            /* Build the per-pass render contexts from the current walk state: native (target 0) always,
             * hi-res (target 1, geometry x hiScale) when supersampling is on. Snapshotting into a ctx is
             * what lets the hi-res pass be split across per-band worker threads afterwards. */
            RenderCtx rcn, rch;
            int hires = HiresActive();
            rcn.clipX = s_drawEnv.clip.x; rcn.clipY = s_drawEnv.clip.y;
            rcn.clipW = s_drawEnv.clip.w; rcn.clipH = s_drawEnv.clip.h;
            rcn.ofsX = s_drawEnv.ofs[0];  rcn.ofsY = s_drawEnv.ofs[1];
            rcn.dither = s_drawModeDither;
            rcn.twMaskX = s_twMaskX; rcn.twMaskY = s_twMaskY; rcn.twOffX = s_twOffX; rcn.twOffY = s_twOffY;
            rcn.target = 0; rcn.scale = 1;
            rch = rcn; rch.target = 1; rch.scale = hiScale;

#ifdef VH_VITA_GPU
            PcProfileTime translucentStart = semi && type != PC_GPU_PRIM_TILE ? PC_PROFILE_START() : 0;
#endif
            switch (type) {
            case PC_GPU_PRIM_POLY_F4: {
                POLY_F4 *q = (POLY_F4 *)cur;
                RVert a = { q->x0, q->y0, 0, 0 }, b = { q->x1, q->y1, 0, 0 };
                RVert c = { q->x2, q->y2, 0, 0 }, d = { q->x3, q->y3, 0, 0 };
#ifdef VH_WIDE_VALIDATE
                if (s_hostWideActive && s_otWorld[nextTok] == OT_FADE) {
                    RenderCtx wide = HostWideContext(&rcn);
                    FillQuad(&wide, (RVert){-54,a.y,0,0}, (RVert){374,b.y,0,0},
                            (RVert){-54,c.y,0,0}, (RVert){374,d.y,0,0},
                            q->r0, q->g0, q->b0, 0, 0, 0, semi, s_drawModeAbr);
                    s_hostQuads++;
                    s_hostFades++;
                    if (semi && s_drawModeAbr == 1 && (q->r0 | q->g0 | q->b0))
                        s_hostFadeFlags |= 1;
                    if (q->r0 != q->g0 || q->g0 != q->b0)
                        s_hostFadeFlags |= 2;
                }
#endif
                PrimLog("F4", 4, q->x0,q->y0, q->x1,q->y1, q->x2,q->y2, q->x3,q->y3,
                        0, 0, semi, s_drawModeAbr, q->r0, q->g0, q->b0);
                FillQuad(&rcn, a, b, c, d, q->r0, q->g0, q->b0, 0, 0, 0, semi, s_drawModeAbr);
                if (hires) HiresAppendQuad(&rch, a, b, c, d, q->r0, q->g0, q->b0, 0, 0, 0, semi, s_drawModeAbr);
                break;
            }
            case PC_GPU_PRIM_POLY_FT4: {
                POLY_FT4 *q = (POLY_FT4 *)cur;
                RVert a = { q->x0, q->y0, q->u0, q->v0 }, b = { q->x1, q->y1, q->u1, q->v1 };
                RVert c = { q->x2, q->y2, q->u2, q->v2 }, d = { q->x3, q->y3, q->u3, q->v3 };
#ifdef VH_WIDE_VALIDATE
                if (s_otWorld[nextTok] == OT_PORTRAIT)
                    HostPortraitPacket(&rcn, q, (const RVert[]){a,b,c,d}, semi);
                if (s_hostWideActive && s_hostAtlasTrace &&
                    ((a.x >= 0 || b.x >= 0 || c.x >= 0 || d.x >= 0) &&
                     (a.x < 320 || b.x < 320 || c.x < 320 || d.x < 320) &&
                     (a.y >= 0 || b.y >= 0 || c.y >= 0 || d.y >= 0) &&
                     (a.y < 240 || b.y < 240 || c.y < 240 || d.y < 240))) {
                    const RVert projected[] = {a,b,c,d};
                    HostAtlasTrace('N', &rcn, q, projected, semi);
                }
                if (s_hostWideActive && s_otWorld[nextTok] && s_otWorld[nextTok] != OT_PORTRAIT) {
                    HostWideQuad(&rcn, q, a, b, c, d, semi);
                    if (s_otWorld[nextTok] == OT_PANORAMA && PC_VitaWidePanoramaFirst(a.x)) {
                        static int loggedPanorama;
                        if (!loggedPanorama) {
                            PC_LOG("[wide-desktop] panorama page=0x%x clut=0x%x uv=%u,%u..%u,%u\n",
                                   q->tpage, q->clut, q->u0, q->v0, q->u3, q->v3);
                            loggedPanorama = 1;
                        }
                        a.x -= 128; b.x -= 128; c.x -= 128; d.x -= 128;
                        HostWideQuad(&rcn, q, a, b, c, d, semi);
                        a.x += 128; b.x += 128; c.x += 128; d.x += 128;
                    }
                }
#endif
                PrimLog("FT4", 4, q->x0,q->y0, q->x1,q->y1, q->x2,q->y2, q->x3,q->y3,
                        q->tpage, q->clut, semi, (q->tpage>>5)&3, q->r0, q->g0, q->b0);
                FillQuad(&rcn, a, b, c, d, q->r0, q->g0, q->b0, 1, q->tpage, q->clut, semi, (q->tpage >> 5) & 3);
                if (hires) HiresAppendQuad(&rch, a, b, c, d, q->r0, q->g0, q->b0, 1, q->tpage, q->clut, semi, (q->tpage >> 5) & 3);
                break;
            }
            case PC_GPU_PRIM_SPRT: {
                SPRT *s = (SPRT *)cur;
                RVert a = { s->x0, s->y0, s->u0, s->v0 };
                RVert b = { s->x0 + s->w, s->y0, s->u0 + s->w, s->v0 };
                RVert c = { s->x0, s->y0 + s->h, s->u0, s->v0 + s->h };
                RVert d = { s->x0 + s->w, s->y0 + s->h, s->u0 + s->w, s->v0 + s->h };
                PrimLog("SPRT", 4, s->x0,s->y0, s->x0+s->w,s->y0, s->x0,s->y0+s->h, s->x0+s->w,s->y0+s->h,
                        s_drawModeTPage, s->clut, semi, s_drawModeAbr, s->r0, s->g0, s->b0);
                FillQuad(&rcn, a, b, c, d, s->r0, s->g0, s->b0, 1, s_drawModeTPage, s->clut, semi, s_drawModeAbr);
                if (hires) HiresAppendQuad(&rch, a, b, c, d, s->r0, s->g0, s->b0, 1, s_drawModeTPage, s->clut, semi, s_drawModeAbr);
                break;
            }
            case PC_GPU_PRIM_TILE: {
                TILE *t = (TILE *)cur;
                PrimLog("TILE", 4, t->x0,t->y0, t->x0+t->w,t->y0, t->x0,t->y0+t->h, t->x0+t->w,t->y0+t->h,
                        0, 0, 0, 0, t->r0, t->g0, t->b0);
                FillRect(&rcn, t->x0, t->y0, t->w, t->h, t->r0, t->g0, t->b0);
                if (hires) HiresAppendRect(&rch, t->x0, t->y0, t->w, t->h, t->r0, t->g0, t->b0);
                break;
            }
            case PC_GPU_PRIM_DR_MODE: {
                DR_MODE *m = (DR_MODE *)cur;
                u32 tw = (u32)m->r0 | ((u32)m->g0 << 8) | ((u32)m->b0 << 16);
                s_drawModeAbr = (int)((m->tpage >> 5) & 3);
                s_drawModeTPage = (int)m->tpage;
                s_drawModeDither = (int)((tw >> 22) & 1);  /* dtd carried in bit 22 */
                if (tw & 0x800000u) { /* texture window present -> update state */
                    s_twMaskX = tw & 0x1f;
                    s_twMaskY = (tw >> 5) & 0x1f;
                    s_twOffX = (tw >> 10) & 0x1f;
                    s_twOffY = (tw >> 15) & 0x1f;
                }
                break;
            }
            default:
                break;
            }
#ifdef VH_VITA_GPU
            PC_PROFILE_END(PCP_GXM_TRANSLUCENT, translucentStart);
#endif
        }
        nextTok = rawTagOfCur;
        /* Fail-soft cycle guard: a cyclic OT link would spin this walk forever (Windows then freezes
         * the process as unresponsive). A legitimate frame is a few thousand prims plus the bucket
         * table, so one million steps only happens on a cycle: dump a tail, drop the frame, keep running. */
        if (++walkSteps > 1000000UL) {
            static int cycleWarned = 0;
            if (!cycleWarned) {
                int d;
                cycleWarned = 1;
                fprintf(stderr, "[libgpu] OT walk exceeded 1M steps -- CYCLIC ordering table; "
                                "dropping the rest of the frame. Chain tail:\n");
                for (d = 0; d < 12 && nextTok; d++) {
                    int b = 0;
                    void *c2 = PC_OtResolve(nextTok, &b);
                    if (!c2) { fprintf(stderr, "  tok=%u UNRESOLVED\n", nextTok); break; }
                    fprintf(stderr, "  tok=%u %s addr=%p type=0x%02x code=0x%02x\n", nextTok,
                            b ? "bucket" : "prim", c2,
                            b ? 0 : PC_GPU_PRIM_TYPE((P_TAG *)c2), ((P_TAG *)c2)->code);
                    nextTok = ((P_TAG *)c2)->tag;
                }
            }
            break;
        }
    }

    TrcFrameEnd();   /* trace record: 'Z' frame delimiter (+ closes the file at the frame cap) */
    if (TrcBenchActive()) return;

    /* Rasterize the deferred hi-res display list (the native pass drew inline above), fanned out
     * across per-band worker threads. */
    if (HiresActive())
        HiresRasterizeThreaded(s_drawEnv.clip.y, s_drawEnv.clip.h);
#ifdef VH_WIDE_VALIDATE
    HostPortraitCapture();
    HostWideCapture();
#endif

    /* Present now, after this frame's rasterization, using the DISPENV the most recent PutDispEnv
     * recorded: every call site pairs PutDispEnv with an immediate DrawOTag. See
     * docs/pc-port/subsystems/gpu.md, "Presentation". */
    if (s_rtTime) { s_rtAccum += clock() - s_rtStart;
        if (++s_rtFrames >= 120) { fprintf(stderr, "[raster] scale=%d  mean %.0f us/frame CPU (%u frames)\n",
            hiScale, (double)s_rtAccum / CLOCKS_PER_SEC * 1e6 / s_rtFrames, s_rtFrames); s_rtAccum = 0; s_rtFrames = 0; } }
#ifdef VH_VITA_GPU
    PC_VitaGpuFrameEnd();
#endif
    PC_PROFILE_END(PCP_DRAW, profileStart);
    PC_UpdateCamOsd(); /* refresh the debug pose label to match this frame (VH_CAM_OSD) */
    PC_MaybeDumpVram(); /* VH_VRAM_DUMP=N: snapshot VRAM to PPM for texture/CLUT triage */
    if (HiresActive()) {                   /* present the supersampled display region */
        HiresPresent(s_dispEnv.disp.x, s_dispEnv.disp.y, s_dispEnv.disp.w, s_dispEnv.disp.h);
    } else {
        unsigned short (*vram)[VRAM_W] = VRAM_AFTER_ACCESS();
        PC_GpuPresent(&vram[0][0], VRAM_W, VRAM_H,
                      s_dispEnv.disp.x, s_dispEnv.disp.y, s_dispEnv.disp.w, s_dispEnv.disp.h);
    }
}

/* ---- primitive initializers ---------------------------------------------- */

void SetSemiTrans(void *p, int abe) {
    if (abe) setcode((P_TAG *)p, (unsigned char)(getcode((P_TAG *)p) | 0x80));
    else setcode((P_TAG *)p, (unsigned char)(getcode((P_TAG *)p) & ~0x80));
}

void SetPolyF4(POLY_F4 *p) { p->tag = 0; setcode(p, PC_GPU_PRIM_POLY_F4); }
void SetPolyFT4(POLY_FT4 *p) { p->tag = 0; setcode(p, PC_GPU_PRIM_POLY_FT4); }
void SetSprt(SPRT *p) { p->tag = 0; setcode(p, PC_GPU_PRIM_SPRT); }
void SetTile(TILE *p) { p->tag = 0; setcode(p, PC_GPU_PRIM_TILE); }

/* ---- TIM parsing: ReadTIM only parses a TIM header; paddr/caddr point into the caller's file
 * buffer, and the caller uploads it. See docs/pc-port/subsystems/gpu.md, "Primitives and
 * rasterisation". */

static unsigned int *s_openTimBase;

int OpenTIM(unsigned int *addr) {
    s_openTimBase = addr;
    return 0;
}

/* Plausibility bounds on a section header (codex 1.3): rejects a garbage size or rect (e.g. from a corrupt/modified TIM) rather than walking the cursor off into memory outside the file buffer or handing back an implausible upload rect.
 * Real sections are at least the 12-byte header, word-aligned, comfortably under this project's largest legitimate section, and target a rect that fits inside the 1024x512 VRAM this port models.
 * Returns NULL (leaving outRect/outData untouched) on rejection; retail sections never trip this. */
static unsigned int *ParseTimSection(unsigned int *sec, RECT *outRect, unsigned int **outData) {
    unsigned int size = sec[0];
    unsigned int destCoord, whWord;
    RECT r;

    if (size < 12 || size > 0x20000 || (size & 3)) return NULL;

    destCoord = sec[1];
    whWord = sec[2];
    r.x = (short)(destCoord & 0xFFFF);
    r.y = (short)(destCoord >> 16);
    r.w = (short)(whWord & 0xFFFF);
    r.h = (short)(whWord >> 16);
    if (r.x < 0 || r.y < 0 || r.x > 1023 || r.y > 511 || r.w < 1 || r.h < 1 ||
        r.x + r.w > 1024 || r.y + r.h > 512)
        return NULL;

    if (outRect) *outRect = r;
    if (outData) *outData = &sec[3];
    return sec + (size / sizeof(unsigned int));
}

TIM_IMAGE *ReadTIM(TIM_IMAGE *t) {
    unsigned int *cursor = s_openTimBase;
    unsigned int mode;
    static RECT s_zeroRect = { 0, 0, 0, 0 };

    cursor++; /* skip the 4-byte magic+version+reserved word */
    mode = *cursor++;
    t->mode = mode;
    t->crect = NULL;
    t->caddr = NULL;
    t->prect = NULL;
    t->paddr = NULL;

    if (mode & 8) {
        static RECT s_clutRect;
        static unsigned int *s_clutAddr;
        unsigned int *next = ParseTimSection(cursor, &s_clutRect, &s_clutAddr);
        /* A malformed CLUT header leaves no reliable offset for the pixel section either --
         * stop here rather than parse into garbage, matching real ReadTIM's "return 0 on
         * failure" contract that core/screen_effects.c and world/dojo.c already check. */
        if (!next) { t->prect = &s_zeroRect; return NULL; }
        cursor = next;
        t->crect = &s_clutRect;
        t->caddr = s_clutAddr;
    }

    {
        static RECT s_pixRect;
        static unsigned int *s_pixAddr;
        unsigned int *next = ParseTimSection(cursor, &s_pixRect, &s_pixAddr);
        if (!next) { t->prect = &s_zeroRect; return NULL; }
        t->prect = &s_pixRect;
        t->paddr = s_pixAddr;
    }

    return t;
}

/* ---- deferred (debug bitmap-font printer, not the game's own core/text.c) ---- */

int FntPrint(const char *fmt, ...) { (void)fmt; return 0; }
unsigned int *FntFlush(int id) { (void)id; return NULL; }
