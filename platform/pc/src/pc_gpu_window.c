/* SDL2 windowing + presentation for the software GPU backend. libgpu.c/pc_raster.c model the PSX
 * VRAM and rasterizer; this file only knows the host window API. The rasterizer stays software-only:
 * SDL presents the finished RGB frame through Metal on macOS and OpenGL on the other desktops. */
#include "pc_vita_log.h"
#include <SDL2/SDL.h>
#if defined(__vita__) && defined(VH_VITA_PUBLIC_BETA)
#include <psp2/ctrl.h>
#endif
#ifdef VH_VITAGL
#include "pc_vitagl.h"
#endif
#if defined(__vita__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#include "pc_profile.h"
#include "pc_spu_async.h"
#ifdef VH_VITA_GPU
#include "pc_vita_gpu.h"
#endif
#ifdef VH_VITA_WIDESCREEN
#include "pc_vita_wide.h"
#include <ctype.h>
#endif
#if !defined(__APPLE__) && !defined(__vita__)
#include <SDL2/SDL_opengl.h>
#endif
#include <stdlib.h>
#include <string.h>

#include "pc_platform.h"
#include "pc_overlay.h"
#ifdef VH_VITA_RELEASE
#include "pc_release_settings.h"
#ifdef VH_VITA_RC1
#include <psp2/display.h>
#include "pc_etc_internal.h"
#include "pc_vita_fps.h"
#include "pc_ff_policy.h"
#ifdef VH_VITA_RC2
#include <AL/al.h>
#include <AL/alc.h>
#include "pc_credit_timing.h"
#endif
#endif
#endif
#include "pc_movie_subs.h"
#ifdef VH_VITA_H264
#include "pc_vita_video.h"
#endif
#include "pc_lang.h"       /* PC_LangSubtitleGlyph / PC_LangUtf8Decode (movie subtitle renderer) */

static SDL_Window *s_window;
#if defined(__APPLE__) || defined(__vita__)
static SDL_Renderer *s_renderer;
static SDL_Texture *s_presentTexture;
static int s_textureW, s_textureH;
#else
static SDL_GLContext s_glCtx;
#endif
static int s_winW, s_winH;               /* actual (scaled) window size */

/* Overlay-facing video settings. g_vhScale is the VH_SCALE integer factor (1..8); g_vhFullscreen is
 * 0/1. Written by PC_GpuSetScale/SetFullscreen (from the options overlay) and read for display;
 * initialised from VH_SCALE / VH_FULLSCREEN in PC_GpuInit. */
int g_vhScale = 2;
int g_vhFullscreen = 0;
/* HD PACK toggle (VH_HDPACK). 0 until a valid pack is auto-detected; pc_hdpack.c's HdDetect() then sets
 * it (persisted VH_HDPACK, or auto-ON on first detect). The overlay binds it directly; libgpu reads it. */
int g_vhHdPack = 0;
static unsigned char *s_rgbaScratch;
#ifdef __vita__
static int s_texturePitch;
#else
static int s_scratchCap;
#endif

static inline unsigned char *PresentPixel(int w, int h, int x, int y) {
#ifdef __vita__
    return s_rgbaScratch + y * s_texturePitch + x * 4;
#else
    return s_rgbaScratch + ((h - 1 - y) * w + x) * 3;
#endif
}

/* --- Debug camera OSD ------------------------------------------------------
 * A tiny self-contained 5x7 bitmap font (digits, a few punctuation marks and the letters the labels
 * need) blitted straight into s_rgbaScratch before host presentation. Enabled via VH_CAM_OSD. */
char g_camOsdText[96] = "";

/* Each glyph: 7 rows, low 5 bits = columns (bit4 = leftmost). */
static const unsigned char FONT_UNKNOWN[7] = {0x1F, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1F};
static const unsigned char FONT_DIGIT[10][7] = {
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},
    {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E},
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},
};
static int glyphRows(char c, unsigned char out[7]) {
    /* Full uppercase A-Z + digits (above) + the punctuation the debug OSD and the options overlay
     * need. bit4 = leftmost of 5 columns. Shared by osdDrawText (debug) and PC_GpuDrawOverlay. */
    static const struct { char c; unsigned char r[7]; } LETTERS[] = {
        {'-', {0, 0, 0, 0x1F, 0, 0, 0}},        {':', {0, 0x04, 0, 0, 0, 0x04, 0}},
        {',', {0, 0, 0, 0, 0, 0x04, 0x08}},     {'(', {0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02}},
        {')', {0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08}},
        {'.', {0, 0, 0, 0, 0, 0, 0x04}},        {'/', {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10}},
        {'*', {0, 0x04, 0x15, 0x0E, 0x15, 0x04, 0}},
        {'?', {0x0E, 0x11, 0x01, 0x06, 0x04, 0, 0x04}},
        /* PlayStation face-button glyphs (sentinel ASCII -> icon), used by the overlay footers:
         * '$'=Square, '@'=Circle, '^'=Triangle, '~'=Cross. Monochrome outlines (the font is 1-colour). */
        {'$', {0x1F, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1F}},   /* square */
        {'@', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},   /* circle */
        {'^', {0x04, 0x04, 0x0A, 0x0A, 0x11, 0x11, 0x1F}},   /* triangle */
        {'~', {0x11, 0x0A, 0x04, 0x04, 0x04, 0x0A, 0x11}},   /* cross */
        {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
        {'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}},
        {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}},
        {'D', {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}},
        {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
        {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
        {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0E}},
        {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
        {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
        {'J', {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C}},
        {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}},
        {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
        {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},
        {'N', {0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11}},
        {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
        {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
        {'Q', {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}},
        {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
        {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},
        {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
        {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
        {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}},
        {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}},
        {'X', {0x11, 0x0A, 0x04, 0x04, 0x04, 0x0A, 0x11}},
        {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}},
        {'Z', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}},
#ifdef VH_VITA_RELEASE
        /* Original five-column bitmaps for the remaining printable ASCII. */
        {'a', {0,0,14,1,15,17,15}},  {'b', {16,16,30,17,17,17,30}},
        {'c', {0,0,14,16,16,17,14}}, {'d', {1,1,15,17,17,17,15}},
        {'e', {0,0,14,17,31,16,14}}, {'f', {6,9,8,28,8,8,8}},
        {'g', {0,0,15,17,15,1,14}},  {'h', {16,16,30,17,17,17,17}},
        {'i', {4,0,12,4,4,4,14}},   {'j', {2,0,6,2,2,18,12}},
        {'k', {16,16,18,20,24,20,18}}, {'l', {12,4,4,4,4,4,14}},
        {'m', {0,0,26,21,21,21,21}}, {'n', {0,0,30,17,17,17,17}},
        {'o', {0,0,14,17,17,17,14}}, {'p', {0,0,30,17,30,16,16}},
        {'q', {0,0,15,17,15,1,1}},   {'r', {0,0,22,25,16,16,16}},
        {'s', {0,0,15,16,14,1,30}},  {'t', {8,8,30,8,8,9,6}},
        {'u', {0,0,17,17,17,19,13}}, {'v', {0,0,17,17,17,10,4}},
        {'w', {0,0,17,17,21,21,10}}, {'x', {0,0,17,10,4,10,17}},
        {'y', {0,0,17,17,15,1,14}},  {'z', {0,0,31,2,4,8,31}},
        {'!', {4,4,4,4,4,0,4}},     {'"', {10,10,10,0,0,0,0}},
        {'#', {10,10,31,10,31,10,10}}, {'%', {17,2,4,4,8,16,17}},
        {'&', {12,18,20,8,21,18,13}}, {'\'', {4,4,8,0,0,0,0}},
        {'+', {0,4,4,31,4,4,0}},    {';', {0,4,0,0,4,4,8}},
        {'<', {1,2,4,8,4,2,1}},     {'=', {0,0,31,0,31,0,0}},
        {'>', {16,8,4,2,4,8,16}},   {'[', {14,8,8,8,8,8,14}},
        {'\\', {16,8,8,4,2,2,1}},   {']', {14,2,2,2,2,2,14}},
        {'_', {0,0,0,0,0,0,31}},    {'`', {8,4,0,0,0,0,0}},
        {'{', {3,4,4,8,4,4,3}},     {'|', {4,4,4,4,4,4,4}},
        {'}', {24,4,4,2,4,4,24}},
#endif
    };
    int i;
    if (c >= '0' && c <= '9') {
        for (i = 0; i < 7; i++) out[i] = FONT_DIGIT[c - '0'][i];
        return 1;
    }
    if (c == ' ') { for (i = 0; i < 7; i++) out[i] = 0; return 1; }
    for (i = 0; i < (int)(sizeof(LETTERS) / sizeof(LETTERS[0])); i++) {
        if (LETTERS[i].c == c) { int j; for (j = 0; j < 7; j++) out[j] = LETTERS[i].r[j]; return 1; }
    }
    for (i = 0; i < 7; i++) out[i] = FONT_UNKNOWN[i];
    return 0;
}

#if defined(__vita__) && defined(VH_VITA_DIAGNOSTICS)
int PC_GpuBenchmarkPresent(const char *heading, const char *progress) {
    if (SDL_GetRenderTarget(s_renderer))
        return SDL_SetError("benchmark progress requires the display target");
    const char *lines[] = {heading, progress};
    enum { SCALE = 3, MAX_CHARS = 48 };
    static SDL_Rect pixels[2 * MAX_CHARS * 5 * 7];
    int count = 0;
    Uint8 r, g, b, a;
    SDL_GetRenderDrawColor(s_renderer, &r, &g, &b, &a);
    for (int line = 0; line < 2; line++) {
        for (int c = 0; c < MAX_CHARS && lines[line][c]; c++) {
            unsigned char rows[7];
            glyphRows(lines[line][c], rows);
            for (int y = 0; y < 7; y++)
                for (int x = 0; x < 5; x++)
                    if (rows[y] & (16 >> x))
                        pixels[count++] = (SDL_Rect){64 + (6 * c + x) * SCALE,
                            100 + 48 * line + y * SCALE, SCALE, SCALE};
        }
    }
    const char *call = "SDL_RenderClear";
    SDL_SetRenderDrawColor(s_renderer, 10, 20, 32, 255);
    int rc = SDL_RenderClear(s_renderer);
    if (!rc) {
        call = "SDL_RenderFillRects";
        SDL_SetRenderDrawColor(s_renderer, 231, 245, 255, 255);
        rc = SDL_RenderFillRects(s_renderer, pixels, count);
    }
    if (!rc) {
        call = "SDL_RenderFlush(progress)";
        rc = SDL_RenderFlush(s_renderer);
    }
    if (rc) PC_LOG("[bench-display-error] call=%s rc=%d SDL=\"%s\"\n", call, rc, SDL_GetError());
    SDL_SetRenderDrawColor(s_renderer, r, g, b, a);
    if (!rc) SDL_RenderPresent(s_renderer);
    return rc;
}
#endif

#ifdef VH_VITA_DIAGNOSTICS
static void DrawDiagLine(SDL_Renderer *renderer, const char *label, int y0) {
    enum { SCALE = 2, X = 128 };
    SDL_Rect pixels[64 * 5 * 7];
    int count = 0;
    int len = strlen(label);
    SDL_Rect background = {X - 3, y0 - 3, len * 6 * SCALE + 6, 7 * SCALE + 6};
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderFillRect(renderer, &background);
    for (int i = 0; i < len; i++) {
        unsigned char rows[7];
        glyphRows(label[i], rows);
        for (int y = 0; y < 7; y++) {
            for (int x = 0; x < 5; x++) {
                if (rows[y] & (16 >> x))
                    pixels[count++] = (SDL_Rect){X + (6 * i + x) * SCALE, y0 + y * SCALE, SCALE, SCALE};
            }
        }
    }
    SDL_SetRenderDrawColor(renderer, 255, 235, 140, 255);
    SDL_RenderFillRects(renderer, pixels, count);
}

#if defined(__vita__) && defined(VH_VITA_PUBLIC_BETA)
static void DrawSetupLines(const char *text, int y, unsigned limit) {
    char buffer[61];
    while (*text && limit--) {
        size_t count = strlen(text);
        if (count >= sizeof(buffer)) {
            count = sizeof(buffer) - 1;
            size_t space = count;
            while (space && text[space] != ' ') --space;
            if (space) count = space;
        }
        memcpy(buffer, text, count);
        buffer[count] = '\0';
        DrawDiagLine(s_renderer, buffer, y);
        y += 25;
        text += count;
        while (*text == ' ') ++text;
    }
}

int PC_GpuSetupRetry(const char *message, const char *discPath) {
    int released = 0;
    for (;;) {
        SDL_SetRenderDrawColor(s_renderer, 10, 20, 32, 255);
        SDL_RenderClear(s_renderer);
        DrawDiagLine(s_renderer, "VANDAL HEARTS - GAME DATA SETUP", 72);
        DrawSetupLines(message, 123, 5);
        DrawDiagLine(s_renderer, "USA disc file", 261);
        DrawSetupLines(discPath, 287, 3);
        DrawDiagLine(s_renderer, "BIOS or KROM folder", 365);
        DrawDiagLine(s_renderer, "ux0:data/vandalhearts/", 391);
        DrawDiagLine(s_renderer, "@ Retry after copying the files       ~ Exit", 460);
        SDL_RenderPresent(s_renderer);
        /* Accept a fresh press only. A held button may have opened the app
         * or may still be down after a previous failed retry. */
        for (unsigned i = 0; i < 12; ++i) {
            SDL_Event event;
            while (SDL_PollEvent(&event))
                if (event.type == SDL_QUIT) return 0;
            SceCtrlData pad;
            if (sceCtrlPeekBufferPositive(0, &pad, 1) > 0) {
                unsigned buttons = pad.buttons & (SCE_CTRL_CIRCLE | SCE_CTRL_CROSS);
                if (!buttons) released = 1;
                else if (released && (buttons & SCE_CTRL_CROSS)) return 0;
                else if (released && (buttons & SCE_CTRL_CIRCLE)) return 1;
            }
            SDL_Delay(16);
        }
    }
}
#endif

#ifdef VH_VITA_WIDESCREEN
static void DrawWideOverlay(SDL_Renderer *renderer) {
    PC_VitaWideReport();
    const char *label = PC_VitaWideOverlay();
    if (!label) return;
    char upper[65];
    unsigned i = 0;
    while (label[i] && i < sizeof(upper) - 1) {
        upper[i] = toupper((unsigned char)label[i]);
        i++;
    }
    upper[i] = '\0';
    DrawDiagLine(renderer, upper, 122);
}
#endif

#ifdef VH_SPU_ASYNC
static void DrawMulticoreOverlay(SDL_Renderer *renderer) {
    for (unsigned i = 0; i < 3; i++) {
        const char *row = PC_MulticoreOverlay(i);
        if (row) DrawDiagLine(renderer, row, 30 + 22 * i);
    }
}
#endif

#ifdef VH_VITA_RELEASE
static void DrawReleaseFPS(SDL_Renderer *renderer) {
    static Uint32 from;
    static unsigned frames, fps;
    if (!g_vhReleaseFPS) { from = frames = fps = 0; return; }
    Uint32 now = SDL_GetTicks();
    if (!from) from = now;
    frames++;
    if (now - from >= 1000) {
        fps = frames * 1000 / (now - from);
        frames = 0;
        from = now;
    }
    char text[16];
    snprintf(text, sizeof(text), "FPS %u", fps);
    DrawDiagLine(renderer, text, 102);
}
#endif

void PC_GpuDrawSlowOverlay(SDL_Renderer *renderer) {
#ifdef VH_VITA_RELEASE
    DrawReleaseFPS(renderer);
    if (g_vhReleaseVerbose || g_pcProfile) {
#endif
    const char *slow = PC_ProfileSlowOverlay();
    char label[64];
    snprintf(label, sizeof(label), "BLEND %s%s%.45s", PC_VitaGpuBlendActive() ? "ON" : "OFF",
             slow ? "  " : "", slow ? slow : "");
    DrawDiagLine(renderer, label, 8);
#ifdef VH_VITA_RELEASE
    }
#endif
#ifdef VH_SPU_ASYNC
    DrawMulticoreOverlay(renderer);
#endif
#ifdef VH_VITA_WIDESCREEN
    DrawWideOverlay(renderer);
#endif
}
#endif

/* Draw `text` into the RGB scratch at screen (sx,sy) top-left, `scale` px per
 * font cell. Scratch is stored bottom-up (row 0 = bottom), so we flip Y here.
 * Draws a black cell behind lit pixels for contrast against the scene. */
static void osdDrawText(int w, int h, int sx, int sy, int scale, const char *text,
                        unsigned char fr, unsigned char fg, unsigned char fb, int drawBg) {
    int ci = 0;
    const char *p;
    for (p = text; *p; p++, ci++) {
        unsigned char rows[7];
        int gx = sx + ci * 6 * scale;
        int r, cbit, dy, dx;
        glyphRows(*p, rows);
        for (r = 0; r < 7; r++) {
            for (cbit = 0; cbit < 5; cbit++) {
                int lit = (rows[r] >> (4 - cbit)) & 1;
                for (dy = 0; dy < scale; dy++) {
                    for (dx = 0; dx < scale; dx++) {
                        int X = gx + cbit * scale + dx;
                        int Y = sy + r * scale + dy;
                        unsigned char *o;
                        if (X < 0 || X >= w || Y < 0 || Y >= h) continue;
                        o = PresentPixel(w, h, X, Y);
                        if (lit) { o[0] = fr; o[1] = fg; o[2] = fb; }
                        else if (drawBg) { o[0] = o[0] >> 2; o[1] = o[1] >> 2; o[2] = o[2] >> 2; } /* dim */
                        /* else: leave the scene pixel untouched (transparent background) */
                    }
                }
            }
        }
    }
}

/* --- In-game options overlay renderer ------------------------------------------------------------
 * Paints the pc_overlay.c menu over the presented frame, into the same bottom-up RGB scratch as the
 * debug OSD: a translucent dark-grey panel, the shared 5x7 font, a light-blue selection, sized to fit. */

/* Blend (r,g,b) at alpha a/255 into the scratch pixel at screen (X,Y) (top-left origin; the scratch
 * is bottom-up, so flip Y here as osdDrawText does). Out-of-bounds is a no-op. */
static void ovlBlend(int w, int h, int X, int Y, int r, int g, int b, int a) {
    unsigned char *o;
    if (X < 0 || X >= w || Y < 0 || Y >= h) return;
    o = PresentPixel(w, h, X, Y);
    o[0] = (unsigned char)((o[0] * (255 - a) + r * a) / 255);
    o[1] = (unsigned char)((o[1] * (255 - a) + g * a) / 255);
    o[2] = (unsigned char)((o[2] * (255 - a) + b * a) / 255);
}

#ifdef VH_VITA_RC1
enum { UI_ATLAS_W = 128, UI_ATLAS_H = 64, UI_MENU_VERTS = 8192 };
static SDL_Texture *s_uiFont;
static SDL_Vertex s_menuVertices[UI_MENU_VERTS];
static int s_menuVertexCount, s_buildingMenu;

static int UiFontReady(void) {
    if (s_uiFont) return 1;
    Uint32 pixels[UI_ATLAS_W * UI_ATLAS_H] = {0};
    for (unsigned ch = 1; ch < 128; ++ch) {
        unsigned char rows[7];
        int x = (ch % 16) * 8, y = (ch / 16) * 8;
        glyphRows(ch, rows);
        for (int row = 0; row < 7; ++row)
            for (int col = 0; col < 5; ++col)
                if (rows[row] & (16 >> col)) pixels[(y + row) * UI_ATLAS_W + x + col] = UINT32_MAX;
    }
    pixels[0] = UINT32_MAX;
    s_uiFont = SDL_CreateTexture(s_renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC,
                                 UI_ATLAS_W, UI_ATLAS_H);
    if (!s_uiFont) return 0;
    if (!SDL_UpdateTexture(s_uiFont, NULL, pixels, UI_ATLAS_W * sizeof(Uint32)) &&
        !SDL_SetTextureScaleMode(s_uiFont, SDL_ScaleModeNearest) &&
        !SDL_SetTextureBlendMode(s_uiFont, SDL_BLENDMODE_BLEND)) return 1;
    SDL_DestroyTexture(s_uiFont);
    s_uiFont = NULL;
    return 0;
}

static void UiQuad(SDL_Vertex *vertices, int *count, int limit, int x, int y, int w, int h,
                   SDL_Color color, int glyph) {
    if (*count + 6 > limit) return;
    static const unsigned char corners[] = {0, 1, 2, 1, 2, 3};
    for (int i = 0; i < 6; ++i) {
        int j = corners[i], right = j & 1, bottom = j >> 1;
        float u = glyph ? ((glyph % 16) * 8 + right * 5) / (float)UI_ATLAS_W : 0.5f / UI_ATLAS_W;
        float v = glyph ? ((glyph / 16) * 8 + bottom * 7) / (float)UI_ATLAS_H : 0.5f / UI_ATLAS_H;
        vertices[(*count)++] = (SDL_Vertex){{x + right * w, y + bottom * h}, color, {u, v}};
    }
}

static void UiText(SDL_Vertex *vertices, int *count, int limit, int x, int y, int scale,
                   const char *text, SDL_Color color) {
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p, x += 6 * scale) {
        if (*p == ' ') continue;
        UiQuad(vertices, count, limit, x, y, 5 * scale, 7 * scale, color, *p < 128 ? *p : '?');
    }
}

void PC_DrawBattleSpeedBadge(void) {
    int mode = PC_BattleSpeedBadge();
    if (!mode || !s_renderer || !UiFontReady()) return;
    int open = PC_BattleSpeedSelectorOpen();
    static SDL_Vertex vertices[256];
    static int count, previous;
    if (previous != (mode | (open << 2))) {
        previous = mode | (open << 2);
        count = 0;
        SDL_Color tint = mode == 1 ? (SDL_Color){190,190,188,175} :
                         mode == 2 ? (SDL_Color){142,216,183,235} : (SDL_Color){236,187,122,235};
        if (open) {
            UiQuad(vertices, &count, SDL_arraysize(vertices), PC_FF_MENU_X, PC_FF_MENU_Y,
                   3 * PC_FF_OPTION_W, PC_FF_OPTION_H, (SDL_Color){23,26,32,240}, 0);
            const char *const labels[] = {"OFF", "2X", "3X"};
            for (int i = 0; i < 3; ++i) {
                int x = PC_FF_MENU_X + i * PC_FF_OPTION_W;
                SDL_Color fg = i + 1 == mode ? (SDL_Color){241,222,182,255} :
                                                (SDL_Color){205,211,215,255};
                UiText(vertices, &count, SDL_arraysize(vertices), x + (i ? 15 : 9),
                       PC_FF_MENU_Y + 9, 2, labels[i], fg);
            }
        } else {
            const int widths[] = {3, 5, 7, 7, 7, 5, 3};
            for (int i = 0; i < 7; ++i)
                UiQuad(vertices, &count, SDL_arraysize(vertices), 946 + (7 - widths[i]) / 2,
                       12 + i, widths[i], 1, tint, 0);
            if (mode > 1) UiText(vertices, &count, SDL_arraysize(vertices), 931, 12, 1,
                                mode == 2 ? "2X" : "3X", tint);
        }
    }
    if (!SDL_RenderGeometry(s_renderer, s_uiFont, vertices, count, NULL, 0))
        PC_BattleSpeedComposed();
}
#endif

static void ovlFillRect(int w, int h, int x, int y, int rw, int rh, int r, int g, int b, int a) {
#ifdef VH_VITA_RC1
    if (s_buildingMenu) {
        UiQuad(s_menuVertices, &s_menuVertexCount, UI_MENU_VERTS, x, y, rw, rh, (SDL_Color){r,g,b,a}, 0);
        return;
    }
#endif
    int dx, dy;
    for (dy = 0; dy < rh; dy++)
        for (dx = 0; dx < rw; dx++)
            ovlBlend(w, h, x + dx, y + dy, r, g, b, a);
}

/* Opaque colored text (no per-cell background -- the panel supplies contrast). 6*scale px per cell. */
static void ovlText(int w, int h, int sx, int sy, int scale, const char *text, int r, int g, int b) {
#ifdef VH_VITA_RC1
    if (s_buildingMenu) {
        UiText(s_menuVertices, &s_menuVertexCount, UI_MENU_VERTS, sx, sy, scale, text, (SDL_Color){r,g,b,255});
        return;
    }
#endif
    int ci = 0;
    const char *p;
    for (p = text; *p; p++, ci++) {
        unsigned char rows[7];
        int gx = sx + ci * 6 * scale, rr, cbit, dy, dx;
        glyphRows(*p, rows);
        for (rr = 0; rr < 7; rr++)
            for (cbit = 0; cbit < 5; cbit++) {
                if (!((rows[rr] >> (4 - cbit)) & 1)) continue;
                for (dy = 0; dy < scale; dy++)
                    for (dx = 0; dx < scale; dx++)
                        ovlBlend(w, h, gx + cbit * scale + dx, sy + rr * scale + dy, r, g, b, 255);
            }
    }
}

static int ovlTextPx(const char *s, int scale) {   /* rendered width; last cell has no trailing gap */
    int n = (int)strlen(s);
    return n > 0 ? (n * 6 - 1) * scale : 0;
}

/* --- Langpack movie subtitles: proportional rendering, two font tiers ---------------------------
 * PRIMARY = the 16x15 wide font (PC_LangSubtitleGlyph16), FALLBACK = the 8x9 small font, chosen PER
 * CUE so a cue never mixes fonts. See docs/pc-port/subsystems/mdec.md, "Movie subtitles". */
#define SUBS_MAX_CPS   192
#define SUBS_MAX_ROWS  8

typedef struct { const unsigned char *rows; int x0, iw, adv; } SubCp;   /* rows NULL = space/tofu */

/* Per-tier metrics, indexed by `wide`. */
static const struct { int cols, rowsN, bpr, gap, spaceAdv, tofuW, lineH, cellH, scaleDiv; }
    SUBS_FONT[2] = {
    { 8, 9, 1, 1, 3, 6, 11, 9, 240 },       /* small 8x9  (1 byte/row, MSB left)  */
    { 16, 15, 2, 2, 6, 10, 18, 15, 320 },   /* wide 16x15 (u16 BE/row, MSB left); scaleDiv 320 ->
                                             * scale 3 on the 960-tall movie scratch = 45px caps
                                             * = the retail burned font's measured proportion */
};

static unsigned subsRowBits(const unsigned char *rows, int bpr, int r) {
    return bpr == 1 ? (unsigned)rows[r] << 8 : ((unsigned)rows[r * 2] << 8) | rows[r * 2 + 1];
}

static void subsInk(const unsigned char *rows, int wide, int *x0, int *iw) {
    unsigned m = 0;
    int i, first = -1, last = -1;
    for (i = 0; i < SUBS_FONT[wide].rowsN; i++) m |= subsRowBits(rows, SUBS_FONT[wide].bpr, i);
    for (i = 0; i < SUBS_FONT[wide].cols; i++)
        if (m & (0x8000u >> i)) { if (first < 0) first = i; last = i; }
    if (first < 0) { *x0 = 0; *iw = 0; }
    else { *x0 = first; *iw = last - first + 1; }
}

/* Decode one line in the given tier. Returns cp count; *missing counts non-space cps with no
 * glyph in THIS tier (the caller uses it for the per-cue fallback decision). */
static int subsDecodeLine(const char *text, SubCp *out, int cap, int *isSpace, int wide,
                          int *missing) {
    const unsigned char *p = (const unsigned char *)text;
    int n = 0;
    while (*p && n < cap) {
        unsigned cp;
        int len = 1;
        if (*p >= 0xC2) { len = PC_LangUtf8Decode(p, &cp); if (len == 0) { cp = *p; len = 1; } }
        else cp = *p;
        out[n].rows = NULL; out[n].x0 = 0; out[n].iw = 0;
        isSpace[n] = (cp == ' ');
        if (cp == ' ') out[n].adv = SUBS_FONT[wide].spaceAdv;
        else {
            const unsigned char *g = wide ? PC_LangSubtitleGlyph16(cp) : PC_LangSubtitleGlyph(cp);
            if (g) {
                subsInk(g, wide, &out[n].x0, &out[n].iw);
                out[n].rows = g;
                out[n].adv = (out[n].iw ? out[n].iw : 2) + SUBS_FONT[wide].gap;
            } else {
                out[n].adv = SUBS_FONT[wide].tofuW + SUBS_FONT[wide].gap;
                (*missing)++;
            }
        }
        n++;
        p += len;
    }
    return n;
}

static void subsBlitCp(int w, int h, int X, int Y, int scale, int wide, const SubCp *g) {
    int r, c, dy, dx;
    if (!g->rows) {                                /* tofu box: outline, glyph-sized */
        int tw = SUBS_FONT[wide].tofuW, th = SUBS_FONT[wide].cellH;
        ovlFillRect(w, h, X, Y, tw * scale, th * scale, 235, 235, 235, 255);
        ovlFillRect(w, h, X + scale, Y + scale, (tw - 2) * scale, (th - 2) * scale, 0, 0, 0, 255);
        return;
    }
    for (r = 0; r < SUBS_FONT[wide].rowsN; r++) {
        unsigned bits = subsRowBits(g->rows, SUBS_FONT[wide].bpr, r);
        for (c = 0; c < g->iw; c++) {
            if (!(bits & (0x8000u >> (g->x0 + c)))) continue;
            for (dy = 0; dy < scale; dy++)
                for (dx = 0; dx < scale; dx++)
                    ovlBlend(w, h, X + c * scale + dx, Y + r * scale + dy, 235, 235, 235, 255);
        }
    }
}

/* Draw one cue's text block centered in its (already covered) scaled rect. Tries the wide font
 * first; if any glyph is missing there, the whole cue re-decodes in the small font (never mixes
 * fonts within a cue). Scale is derived per tier so both render at the same on-screen size. */
static void subsDrawCueText(int w, int h, int sx, int sy, int sw, int sh,
                            int lineCount, const char lines[][PC_SUBS_MAX_TEXT]) {
    static SubCp cps[SUBS_MAX_CPS];
    static int isSpace[SUBS_MAX_CPS];
    struct { int line, s, e, width; } rows[SUBS_MAX_ROWS];
    int nRows = 0, li, ri, blockH, ty, wide, scale, lineH, maxW;
    int counts[PC_SUBS_MAX_LINES], starts[PC_SUBS_MAX_LINES];
    int used, missing, pass;

    /* Decode every line into one shared array (wide pass, then small if anything was missing). */
    for (pass = 0; pass < 2; pass++) {
        wide = (pass == 0);
        used = 0; missing = 0;
        for (li = 0; li < lineCount && li < PC_SUBS_MAX_LINES; li++) {
            starts[li] = used;
            counts[li] = subsDecodeLine(lines[li], cps + used, SUBS_MAX_CPS - used,
                                        isSpace + used, wide, &missing);
            used += counts[li];
        }
        if (missing == 0 || !wide) break;         /* small pass keeps its tofu boxes */
    }
    scale = h / SUBS_FONT[wide].scaleDiv;
    if (scale < 1) scale = 1;
    lineH = SUBS_FONT[wide].lineH * scale;
    maxW = sw - 6 * scale;
    for (li = 0; li < lineCount && li < PC_SUBS_MAX_LINES; li++) {
        int s = starts[li], end = starts[li] + counts[li];
        while (s < end && nRows < SUBS_MAX_ROWS) {
            int i = s, wsum = 0, lastSpace = -1, e;
            while (i < end) {
                if (isSpace[i]) lastSpace = i;
                if (wsum + cps[i].adv * scale > maxW && i > s) break;
                wsum += cps[i].adv * scale;
                i++;
            }
            if (i < end && lastSpace > s) { e = lastSpace; i = lastSpace + 1; }  /* break at space */
            else e = i;
            while (e > s && isSpace[e - 1]) e--;                                 /* trim trailing */
            if (e > s) {
                int wsum2 = 0, k;
                for (k = s; k < e; k++) wsum2 += cps[k].adv * scale;
                rows[nRows].line = li; rows[nRows].s = s; rows[nRows].e = e;
                rows[nRows].width = wsum2 - SUBS_FONT[wide].gap * scale;         /* no trailing gap */
                nRows++;
            }
            s = i;
            while (s < end && isSpace[s]) s++;
        }
    }
    if (nRows == 0) return;
    blockH = nRows * lineH - (lineH - SUBS_FONT[wide].cellH * scale);
    ty = sy + (sh - blockH) / 2;
    if (ty < sy) ty = sy;
    for (ri = 0; ri < nRows; ri++) {
        int X = sx + (sw - rows[ri].width) / 2, k;
        if (X < sx) X = sx;
        for (k = rows[ri].s; k < rows[ri].e; k++) {
            if (!isSpace[k]) subsBlitCp(w, h, X, ty, scale, wide, &cps[k]);
            X += cps[k].adv * scale;
        }
        ty += lineH;
    }
}

/* Shared overlay layout constants (scale-1 base units) + panel box. */
#define OVL_PADX1 8
#define OVL_PADY1 7
#define OVL_LINE1 10
#define OVL_TGAP1 6
#define OVL_GLY1  7

static void ovlPanelBox(int w, int h, int px, int py, int panelW, int panelH) {
    ovlFillRect(w, h, px, py, panelW, panelH, 26, 29, 36, 216);           /* translucent dark grey */
    ovlFillRect(w, h, px, py, panelW, 1, 92, 108, 134, 235);             /* cool-grey border */
    ovlFillRect(w, h, px, py + panelH - 1, panelW, 1, 92, 108, 134, 235);
    ovlFillRect(w, h, px, py, 1, panelH, 92, 108, 134, 235);
    ovlFillRect(w, h, px + panelW - 1, py, 1, panelH, 92, 108, 134, 235);
}

/* Largest integer scale at which a `base`-px (scale-1) panel still fits width `w` with margins. */
static int ovlFitScale(int w, int base) {
    int s = 1;
    while ((s + 1) * (base + 2 * OVL_PADX1) <= w - 8) s++;
    return s;
}

/* Overlay button-label style (1 == XBOX; see libetc.c PC_ButtonLabelStyle). Only the port overlay's
 * own footers swap PlayStation symbols for Xbox letters; the game's prompts are untouched. */
extern int PC_ButtonLabelStyle(void);
extern const char *PC_OverlayItemWidestValue(int i);
/* Escape's quit confirmation (pc_overlay.c): opens the overlay on a CONF_QUIT prompt, or -- if the
 * overlay is already open -- closes it (Escape as Back). Used by PC_GpuPumpEvents below. */
extern void PC_OverlayRequestQuit(void);
#define OVL_LABELS_XBOX (PC_ButtonLabelStyle() == 1)

/* ALL overlay screens share ONE glyph scale, so a sub-window never renders at a different size than
 * the list it opened from. The scale tracks the internal resolution (the presented buffer is
 * 320 * VH_INTERNAL_SCALE wide), sized from the MAIN list and clamped DOWN only if it would not fit. */
static int ovlSharedScale(int w) {
    int i, count = PC_OverlayCount(), base = 0, want, fit;
    for (i = 0; i < count; i++) {
        const char *label, *wv; int lw;
        PC_OverlayItem(i, &label, NULL);
        wv = PC_OverlayItemWidestValue(i);
        lw = ovlTextPx(label, 1) + (wv ? 12 + ovlTextPx(wv, 1) : 0);
        if (lw > base) base = lw;
    }
    want = w / 320;                          /* 320 = native fb width; buffer is 320*scale wide => scale */
    if (want < 1) want = 1;
    fit = ovlFitScale(w, base);              /* cap so the main list still fits (defensive) */
    return want < fit ? want : fit;
}

/* MAIN: the settings list. */
static void drawMain(int w, int h) {
    const char *title = PC_OverlayTitle();
    int count = PC_OverlayCount(), sel = PC_OverlaySelected();
    int scale, i, base = ovlTextPx(title, 1);
    int padX, padY, lineH, titleGap, panelW, panelH, px, py, ty;
    for (i = 0; i < count; i++) {
        const char *label, *wv;
        int lw;
        PC_OverlayItem(i, &label, NULL);
        wv = PC_OverlayItemWidestValue(i);   /* size to the widest value, not the current one */
        lw = ovlTextPx(label, 1) + (wv ? 12 + ovlTextPx(wv, 1) : 0);
        if (lw > base) base = lw;
    }
    scale = ovlSharedScale(w);   /* all screens use the main list's scale (consistent) */
    padX = OVL_PADX1 * scale; padY = OVL_PADY1 * scale; lineH = OVL_LINE1 * scale; titleGap = OVL_TGAP1 * scale;
    panelW = base * scale + 2 * padX;
    panelH = padY + OVL_GLY1 * scale + titleGap + count * lineH + padY;
    px = (w - panelW) / 2; py = (h - panelH) / 2;
    ovlPanelBox(w, h, px, py, panelW, panelH);
    ty = py + padY;
    ovlText(w, h, px + (panelW - ovlTextPx(title, scale)) / 2, ty, scale, title, 168, 198, 236);
    ty += OVL_GLY1 * scale + titleGap;
    for (i = 0; i < count; i++) {
        const char *label, *val;
        int selected = (i == sel), disabled = PC_OverlayItemDisabled(i);
        int lr = selected ? 122 : 200, lg = selected ? 182 : 206, lb = selected ? 240 : 214;
        if (disabled) { lr = 96; lg = 100; lb = 110; }
        PC_OverlayItem(i, &label, &val);
        if (selected) ovlFillRect(w, h, px + 3, ty - 2, panelW - 6, OVL_GLY1 * scale + 3, 48, 56, 72, 235);
        ovlText(w, h, px + padX, ty, scale, label, lr, lg, lb);
        if (val) ovlText(w, h, px + panelW - padX - ovlTextPx(val, scale), ty, scale, val, lr, lg, lb);
        ty += lineH;
    }
}

/* SAVES: the archive browser -- flat list (scrolls), a position line if long, and a 2-line legend. */
static void drawSaves(int w, int h) {
    int xbox = OVL_LABELS_XBOX;   /* PS: $=Square @=Circle ^=Triangle ~=Cross (glyph font entries) */
    const char *L1 = xbox ? "X: BACK UP   B: RESTORE"  : "$: BACK UP   @: RESTORE";
    const char *L2 = xbox ? "Y: DELETE   A: BACK"      : "^: DELETE   ~: BACK";
    const char *L3 = "START: INSPECT FILE CONTENT";  /* START is the same label on both */
    static const char *EMPTY = "(NO BACKUPS YET)";
    const int MAXVIS = 6;
    const char *title = PC_OverlayTitle();
    const char *status = PC_OverlaySaveStatus();
    int count = PC_OverlaySaveCount(), sel = PC_OverlaySaveSelected();
    int scale, i, base, visN, scrollOff = 0, showPos, bodyLines;
    int padX, padY, lineH, titleGap, panelW, panelH, px, py, ty;
    char posbuf[32];

    base = ovlTextPx(title, 1);
    if (ovlTextPx(L1, 1) > base) base = ovlTextPx(L1, 1);
    if (ovlTextPx(L2, 1) > base) base = ovlTextPx(L2, 1);
    if (ovlTextPx(L3, 1) > base) base = ovlTextPx(L3, 1);
    if (count == 0 && ovlTextPx(EMPTY, 1) > base) base = ovlTextPx(EMPTY, 1);
    if (status && status[0] && ovlTextPx(status, 1) > base) base = ovlTextPx(status, 1);
    for (i = 0; i < count; i++) { int lw = ovlTextPx(PC_OverlaySaveLabel(i), 1); if (lw > base) base = lw; }

    visN = (count < MAXVIS) ? count : MAXVIS;
    if (count == 0) visN = 1;                            /* the EMPTY line occupies a row */
    if (count > MAXVIS) {                                /* scroll window follows the cursor */
        scrollOff = sel - MAXVIS / 2;
        if (scrollOff < 0) scrollOff = 0;
        if (scrollOff > count - MAXVIS) scrollOff = count - MAXVIS;
    }
    showPos = (count > MAXVIS) ? 1 : 0;
    bodyLines = visN + showPos + ((status && status[0]) ? 1 : 0) + 1 /*separator*/ + 3 /*legend*/;

    scale = ovlSharedScale(w);   /* all screens use the main list's scale (consistent) */
    padX = OVL_PADX1 * scale; padY = OVL_PADY1 * scale; lineH = OVL_LINE1 * scale; titleGap = OVL_TGAP1 * scale;
    panelW = base * scale + 2 * padX;
    panelH = padY + OVL_GLY1 * scale + titleGap + bodyLines * lineH + padY;
    px = (w - panelW) / 2; py = (h - panelH) / 2;
    ovlPanelBox(w, h, px, py, panelW, panelH);
    ty = py + padY;
    ovlText(w, h, px + (panelW - ovlTextPx(title, scale)) / 2, ty, scale, title, 168, 198, 236);
    ty += OVL_GLY1 * scale + titleGap;

    if (count == 0) {
        ovlText(w, h, px + (panelW - ovlTextPx(EMPTY, scale)) / 2, ty, scale, EMPTY, 130, 134, 142);
        ty += lineH;
    } else {
        for (i = 0; i < visN; i++) {
            int idx = scrollOff + i, selected = (idx == sel);
            const char *label = PC_OverlaySaveLabel(idx);
            int lr = selected ? 122 : 200, lg = selected ? 182 : 206, lb = selected ? 240 : 214;
            if (selected) ovlFillRect(w, h, px + 3, ty - 2, panelW - 6, OVL_GLY1 * scale + 3, 48, 56, 72, 235);
            ovlText(w, h, px + padX, ty, scale, label ? label : "", lr, lg, lb);
            if (PC_OverlaySaveActive(idx))               /* mark the archive matching the current card */
                ovlText(w, h, px + panelW - padX - ovlTextPx("(*)", scale), ty, scale, "(*)", 150, 210, 160);
            ty += lineH;
        }
    }
    if (showPos) {
        snprintf(posbuf, sizeof(posbuf), "( %d / %d )", sel + 1, count);
        ovlText(w, h, px + (panelW - ovlTextPx(posbuf, scale)) / 2, ty, scale, posbuf, 130, 134, 142);
        ty += lineH;
    }
    if (status && status[0]) {
        int bad = strstr(status, "FAILED") != NULL || strstr(status, "INVALID") != NULL;
        ovlText(w, h, px + (panelW - ovlTextPx(status, scale)) / 2, ty, scale, status,
                bad ? 235 : 150, bad ? 112 : 210, bad ? 112 : 160);
        ty += lineH;
    }
    ovlFillRect(w, h, px + padX, ty + OVL_GLY1 * scale / 2, panelW - 2 * padX, 1, 92, 108, 134, 200);
    ty += lineH;
    ovlText(w, h, px + (panelW - ovlTextPx(L1, scale)) / 2, ty, scale, L1, 150, 170, 190); ty += lineH;
    ovlText(w, h, px + (panelW - ovlTextPx(L2, scale)) / 2, ty, scale, L2, 150, 170, 190); ty += lineH;
    ovlText(w, h, px + (panelW - ovlTextPx(L3, scale)) / 2, ty, scale, L3, 150, 170, 190);
}

/* CONFIRM: a small centered prompt (message + target + options). */
static void drawConfirm(int w, int h) {
    const char *title = PC_OverlayTitle(), *msg = PC_OverlayConfirmMsg(), *tgt = PC_OverlayConfirmTarget();
    int n = PC_OverlayConfirmCount(), sel = PC_OverlayConfirmSelected();
    int scale, i, base, bodyLines, hasTgt = (tgt && tgt[0]) ? 1 : 0;
    int padX, padY, lineH, titleGap, panelW, panelH, px, py, ty;

    base = ovlTextPx(title, 1);
    if (ovlTextPx(msg, 1) > base) base = ovlTextPx(msg, 1);
    if (hasTgt && ovlTextPx(tgt, 1) > base) base = ovlTextPx(tgt, 1);
    for (i = 0; i < n; i++) { int lw = ovlTextPx(PC_OverlayConfirmOption(i), 1); if (lw > base) base = lw; }

    bodyLines = 1 /*msg*/ + hasTgt + 1 /*separator*/ + n;
    scale = ovlSharedScale(w);   /* all screens use the main list's scale (consistent) */
    padX = OVL_PADX1 * scale; padY = OVL_PADY1 * scale; lineH = OVL_LINE1 * scale; titleGap = OVL_TGAP1 * scale;
    panelW = base * scale + 2 * padX;
    panelH = padY + OVL_GLY1 * scale + titleGap + bodyLines * lineH + padY;
    px = (w - panelW) / 2; py = (h - panelH) / 2;
    ovlPanelBox(w, h, px, py, panelW, panelH);
    ty = py + padY;
    ovlText(w, h, px + (panelW - ovlTextPx(title, scale)) / 2, ty, scale, title, 168, 198, 236);
    ty += OVL_GLY1 * scale + titleGap;
    {
        int mr = 210, mg = 214, mb = 220;                       /* neutral question */
        if (PC_OverlayConfirmMsgWarn()) { mr = 236; mg = 96; mb = 96; }   /* destructive -> red */
        ovlText(w, h, px + (panelW - ovlTextPx(msg, scale)) / 2, ty, scale, msg, mr, mg, mb); ty += lineH;
    }
    if (hasTgt) {
        int tr = 150, tg = 170, tb = 190;                       /* neutral label */
        if (PC_OverlayConfirmTargetWarn()) { tr = 236; tg = 96; tb = 96; }   /* warning -> red */
        ovlText(w, h, px + (panelW - ovlTextPx(tgt, scale)) / 2, ty, scale, tgt, tr, tg, tb); ty += lineH;
    }
    ovlFillRect(w, h, px + padX, ty + OVL_GLY1 * scale / 2, panelW - 2 * padX, 1, 92, 108, 134, 200); ty += lineH;
    for (i = 0; i < n; i++) {
        int selected = (i == sel);
        const char *opt = PC_OverlayConfirmOption(i);
        int lr = selected ? 122 : 200, lg = selected ? 182 : 206, lb = selected ? 240 : 214;
        if (selected) ovlFillRect(w, h, px + 3, ty - 2, panelW - 6, OVL_GLY1 * scale + 3, 48, 56, 72, 235);
        ovlText(w, h, px + (panelW - ovlTextPx(opt, scale)) / 2, ty, scale, opt, lr, lg, lb);
        ty += lineH;
    }
}

/* DETAIL: the three regular slots inside the inspected archive. */
static void drawDetail(int w, int h) {
    const char *LEG = OVL_LABELS_XBOX ? "A: BACK" : "~: BACK";   /* ~ = PS Cross glyph */
    const char *title = PC_OverlayDetailTitle();
    int scale, i, base, bodyLines;
    int padX, padY, lineH, titleGap, panelW, panelH, px, py, ty;
    char rows[3][48];
    for (i = 0; i < 3; i++) {
        const char *cap = PC_OverlayDetailSlot(i);
        snprintf(rows[i], sizeof(rows[i]), "SLOT %d   %s", i + 1, cap ? cap : "EMPTY");
    }
    base = ovlTextPx(title, 1);
    if (ovlTextPx(LEG, 1) > base) base = ovlTextPx(LEG, 1);
    for (i = 0; i < 3; i++) { int lw = ovlTextPx(rows[i], 1); if (lw > base) base = lw; }
    bodyLines = 3 /*slots*/ + 1 /*separator*/ + 1 /*legend*/;
    scale = ovlSharedScale(w);   /* all screens use the main list's scale (consistent) */
    padX = OVL_PADX1 * scale; padY = OVL_PADY1 * scale; lineH = OVL_LINE1 * scale; titleGap = OVL_TGAP1 * scale;
    panelW = base * scale + 2 * padX;
    panelH = padY + OVL_GLY1 * scale + titleGap + bodyLines * lineH + padY;
    px = (w - panelW) / 2; py = (h - panelH) / 2;
    ovlPanelBox(w, h, px, py, panelW, panelH);
    ty = py + padY;
    ovlText(w, h, px + (panelW - ovlTextPx(title, scale)) / 2, ty, scale, title, 168, 198, 236);
    ty += OVL_GLY1 * scale + titleGap;
    for (i = 0; i < 3; i++) {
        int empty = (PC_OverlayDetailSlot(i) == NULL);
        int lr = empty ? 120 : 200, lg = empty ? 124 : 206, lb = empty ? 132 : 214;
        ovlText(w, h, px + padX, ty, scale, rows[i], lr, lg, lb);
        ty += lineH;
    }
    ovlFillRect(w, h, px + padX, ty + OVL_GLY1 * scale / 2, panelW - 2 * padX, 1, 92, 108, 134, 200); ty += lineH;
    ovlText(w, h, px + (panelW - ovlTextPx(LEG, scale)) / 2, ty, scale, LEG, 150, 170, 190);
}

#ifdef VH_VITA_RELEASE
/* One line of monospace help. The caller supplies room for the final NUL. */
#ifdef VH_VITA_RC2
static unsigned CreditSkipButtons(void) {
    SceCtrlData pad = {0};
    if (sceCtrlPeekBufferPositive(0, &pad, 1) < 1) return 0;
    return pad.buttons & (SCE_CTRL_START | SCE_CTRL_CROSS | SCE_CTRL_CIRCLE);
}

void PC_ReleasePortCredit(void) {
    static int shown;
    if (shown) return;
    shown = 1;
    if (!s_renderer || !PC_VitaGpuPrepareDisplay()) return;
    SDL_Surface *image = SDL_LoadBMP("app0:/port-credit.bmp");
    if (!image) return;
    SDL_Rect dst = {(960 - image->w) / 2, (544 - image->h) / 2, image->w, image->h};
    SDL_Texture *card = SDL_CreateTextureFromSurface(s_renderer, image);
    SDL_FreeSurface(image);
    if (!card) return;

    SDL_AudioSpec spec;
    Uint8 *pcm = NULL;
    Uint32 bytes = 0;
    ALuint source = 0, buffer = 0;
    double duration = 2.0;
    const char *mute = getenv("VH_SEQ_MUTE");
    extern float PC_PortCreditGain(void);
    PC_SpuMenuPause(1);
    if (!g_pcAudioBypass && !(mute && !strcmp(mute, "1")) && alcGetCurrentContext() &&
        SDL_LoadWAV("app0:/card.wav", &spec, &pcm, &bytes) &&
        spec.format == AUDIO_S16LSB && (spec.channels == 1 || spec.channels == 2) &&
        spec.freq > 0 && bytes && bytes < 4000000) {
        alGetError();
        alGenBuffers(1, &buffer);
        alGenSources(1, &source);
        if (buffer && source) {
            alBufferData(buffer, spec.channels == 1 ? AL_FORMAT_MONO16 : AL_FORMAT_STEREO16,
                         pcm, bytes, spec.freq);
            alSourcei(source, AL_BUFFER, buffer);
            alSourcef(source, AL_GAIN, SDL_clamp(PC_PortCreditGain(), 0.0f, 1.0f));
            alSourcePlay(source);
            if (alGetError() == AL_NO_ERROR)
                duration = (double)bytes / (spec.freq * spec.channels * 2);
            else {
                alDeleteSources(1, &source);
                source = 0;
            }
        } else if (source) {
            alDeleteSources(1, &source);
            source = 0;
        }
    }
    if (pcm) SDL_FreeWAV(pcm);

    Uint64 hz = SDL_GetPerformanceFrequency(), start = SDL_GetPerformanceCounter(), next = start;
    int skipArmed = !CreditSkipButtons(), started = 0;
    for (;;) {
        unsigned buttons = CreditSkipButtons();
        if (!buttons) skipArmed = 1;
        else if (skipArmed) break;
        double wall = (SDL_GetPerformanceCounter() - start) / (double)hz;
        double time = wall;
        if (source) {
            ALfloat offset = 0;
            ALint state = 0;
            alGetSourcei(source, AL_SOURCE_STATE, &state);
            alGetSourcef(source, AL_SEC_OFFSET, &offset);
            if (offset > 0) started = 1;
            if ((state == AL_STOPPED && started) || wall > duration + 0.75) break;
            if (wall > 0.35 && !started && state != AL_PLAYING) {
                alDeleteSources(1, &source);
                source = 0;
                duration = 2.0;
            } else time = offset;
        }
        if (time >= duration) break;
        Uint8 light = PC_CreditLight(time, duration);
        SDL_SetRenderDrawColor(s_renderer, 0, 0, 0, 255);
        SDL_RenderClear(s_renderer);
        SDL_SetTextureColorMod(card, light, light, light);
        if (SDL_RenderCopy(s_renderer, card, NULL, &dst)) break;
        SDL_RenderPresent(s_renderer);
        next += hz / 60;
        Uint64 now = SDL_GetPerformanceCounter();
        if (now < next) SDL_Delay(1000 * (next - now) / hz);
        else if (now - next > hz / 60) next = now;
    }
    if (source) { alSourceStop(source); alDeleteSources(1, &source); }
    if (buffer) alDeleteBuffers(1, &buffer);
    SDL_DestroyTexture(card);
    PC_SpuMenuPause(0);
    PC_ReleaseSuppressCreditSkip();
}
#endif

static const char *releaseWrapLine(const char *text, char *line, size_t cap) {
    size_t end = strlen(text);
    if (end >= cap) {
        end = cap - 1;
        while (end && text[end] != ' ') end--;
        if (!end) end = cap - 1;
    }
    memcpy(line, text, end);
    line[end] = '\0';
    text += end;
    while (*text == ' ') text++;
    return text;
}

static void drawReleaseSettings(int w, int h) {
    const int scale = 3, x = 130, y = 48, panelW = 700, panelH = 448, left = x + 27;
    int count = PC_ReleaseMenuCount(), sel = PC_ReleaseMenuSelected(), top = 0;
    enum { ROWS = 8, STEP = 34 };
    if (sel >= ROWS) top = sel - ROWS + 1;
    ovlPanelBox(w, h, x, y, panelW, panelH);
    ovlFillRect(w, h, x + 2, y + 2, panelW - 4, 54, 42, 58, 84, 255);
    ovlText(w, h, left, y + 17, scale, PC_ReleaseMenuTitle(), 231, 213, 158);
    for (int i = top; i < count && i < top + ROWS; ++i) {
        const char *value;
        const char *label = PC_ReleaseMenuRow(i, &value);
        int yy = y + 69 + STEP * (i - top);
        if (i == sel) {
            ovlFillRect(w, h, x + 8, yy - 5, panelW - 16, 30, 61, 83, 116, 255);
            ovlText(w, h, x + 13, yy + 3, 2, ">", 239, 218, 157);
        }
        ovlText(w, h, left + 10, yy + 3, 2, label, 226, 226, 232);
        if (value) ovlText(w, h, x + panelW - 27 - ovlTextPx(value, 2), yy + 3, 2,
                           value, 235, 211, 155);
    }
    if (count > ROWS) {
        int yy = y + 68 + top * 238 / (count - ROWS);
        ovlFillRect(w, h, x + panelW - 10, y + 68, 2, 260, 86, 109, 137, 255);
        ovlFillRect(w, h, x + panelW - 11, yy, 4, 22, 231, 213, 158, 255);
    }
    ovlFillRect(w, h, left, y + 345, panelW - 54, 1, 105, 118, 138, 255);
    const char *help = PC_ReleaseMenuHelp();
    char line[55];
    for (int i = 0; i < 2 && *help; ++i) {
        help = releaseWrapLine(help, line, sizeof(line));
        ovlText(w, h, left, y + 351 + i * 16, 2, line, 206, 213, 224);
    }
    ovlText(w, h, left, y + 386, 2, PC_ReleaseMenuStatus(), 235, 211, 155);
    ovlText(w, h, left, y + 403, 2, PC_ReleaseMenuClockLine(), 206, 213, 224);
    ovlText(w, h, left, y + 428, 1, "D-PAD MOVE/EDIT    CIRCLE CONFIRM    CROSS BACK    * RESTART", 163, 181, 201);
}

#ifdef VH_VITA_RC1
static SDL_Texture *s_menuBackground[2];
static unsigned s_menuBackgroundIndex, s_cachedMenuRevision;
static int s_menuCaptured, s_menuHasBackground;

void PC_ReleaseMenuEnd(void) {
    s_menuCaptured = s_menuHasBackground = 0;
    s_cachedMenuRevision = 0;
}

static void CaptureMenuBackground(void) {
    SceDisplayFrameBuf display = {.size = sizeof(display)};
    s_menuCaptured = 1;
    if (sceDisplayGetFrameBuf(&display, SCE_DISPLAY_SETBUF_IMMEDIATE) < 0 ||
        !display.base || display.width != 960 || display.height != 544 ||
        display.pitch < display.width || display.pixelformat != SCE_DISPLAY_PIXELFORMAT_A8B8G8R8) return;
    s_menuBackgroundIndex ^= 1;
    SDL_Texture **texture = &s_menuBackground[s_menuBackgroundIndex];
    if (!*texture) *texture = SDL_CreateTexture(s_renderer, SDL_PIXELFORMAT_ABGR8888,
                                                SDL_TEXTUREACCESS_STREAMING, 960, 544);
    if (*texture && !SDL_UpdateTexture(*texture, NULL, display.base, display.pitch * 4))
        s_menuHasBackground = 1;
}

int PC_ReleaseDrawMenu(void) {
    if (!s_renderer || !UiFontReady() || !PC_VitaGpuPrepareDisplay()) return 0;
    if (!s_menuCaptured) CaptureMenuBackground();
    unsigned revision = PC_ReleaseMenuRevision();
    if (revision != s_cachedMenuRevision) {
        s_menuVertexCount = 0;
        s_buildingMenu = 1;
        PC_GpuDrawOverlay(960, 544);
        s_buildingMenu = 0;
        s_cachedMenuRevision = revision;
    }
    if (s_menuHasBackground) {
        if (SDL_RenderCopy(s_renderer, s_menuBackground[s_menuBackgroundIndex], NULL, NULL)) return 0;
    } else {
        SDL_SetRenderDrawColor(s_renderer, 12, 20, 32, 255);
        if (SDL_RenderClear(s_renderer)) return 0;
    }
    if (SDL_RenderGeometry(s_renderer, s_uiFont, s_menuVertices, s_menuVertexCount, NULL, 0)) return 0;
    SDL_RenderPresent(s_renderer);
    return 1;
}
#else
void PC_ReleaseDrawMenu(void) {
    static SDL_Texture *menu;
    enum { W = 960, H = 544 };
    if (!s_renderer) return;
    if (menu && !PC_VitaGpuSyncMovieUpload(s_renderer)) return;
    if (!menu) menu = SDL_CreateTexture(s_renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, W, H);
    if (!menu) return;
    void *pixels;
    if (SDL_LockTexture(menu, NULL, &pixels, &s_texturePitch)) return;
    s_rgbaScratch = pixels;
    memset(pixels, 0, H * s_texturePitch);
    PC_GpuDrawOverlay(W, H);
    SDL_UnlockTexture(menu);
    s_rgbaScratch = NULL;
    SDL_SetRenderTarget(s_renderer, NULL);
    SDL_RenderCopy(s_renderer, menu, NULL, NULL);
    SDL_RenderPresent(s_renderer);
}
#endif
#endif

void PC_GpuDrawOverlay(int w, int h) {
    switch (PC_OverlayScreen()) {
#ifdef VH_VITA_RELEASE
    case OVL_SCREEN_SETTINGS: if (w == 960 && h == 544) drawReleaseSettings(w, h); break;
#endif
    case OVL_SCREEN_SAVES:   drawSaves(w, h);   break;
    case OVL_SCREEN_CONFIRM: drawConfirm(w, h); break;
    case OVL_SCREEN_DETAIL:  drawDetail(w, h);  break;
    default:                 drawMain(w, h);    break;
    }
}

int PC_GpuInit(int width, int height, const char *title) {
#ifdef VH_VITA_RC1
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
#endif
#if defined(_WIN32) || defined(__vita__)
    /* The Windows build defines SDL_MAIN_HANDLED (the entry point is the game's own main(), not
     * SDL_main), so SDL's startup hook never runs -- tell SDL main is handled before the first init,
     * or SDL_Init warns and skips some Windows-specific setup. Idempotent if the window is re-opened. */
    SDL_SetMainReady();
#endif
    if (SDL_WasInit(SDL_INIT_VIDEO) == 0) {
        /* No forced video driver -- SDL auto-picks (Wayland on a Wayland session, X11 on X11,
         * "windows"/"cocoa" elsewhere) and an explicit SDL_VIDEODRIVER env var still overrides.
         * Native Wayland runs at full speed, so nothing here needs to force "x11". */
        if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
            PC_LOG( "PC_Gpu: SDL video init failed (no display?): %s\n", SDL_GetError());
            return 0;
        }
    }
    /* Display scale: the game renders a native 320x240 framebuffer; the window opens at native*VH_SCALE
     * (default 2, nearest-neighbour) and the present path re-letterboxes to any window size each frame.
     * Distinct from VH_INTERNAL_SCALE (render supersampling), resolved here so the overlay sees a value. */
#ifdef __vita__
    width = 960;
    height = 544;
    g_vhScale = 1;
    g_vhFullscreen = 1;
    PC_GpuSetInternalScale(1);
#else
    {
        int scale = 2;
        const char *env = getenv("VH_SCALE");
        const char *fs, *isc;
        if (env) { scale = atoi(env); if (scale < 1) scale = 1; if (scale > 8) scale = 8; }
        width  *= scale;
        height *= scale;
        g_vhScale = scale;
        fs = getenv("VH_FULLSCREEN");
        g_vhFullscreen = (fs && fs[0] == '1') ? 1 : 0;
        isc = getenv("VH_INTERNAL_SCALE");
        PC_GpuSetInternalScale(isc ? atoi(isc) : 1);   /* resolve g_vhInternalScale (1 = off) */
    }
#endif
    s_window = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                 width, height,
#if defined(__vita__)
                                 SDL_WINDOW_FULLSCREEN_DESKTOP);
#elif defined(__APPLE__)
                                 SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
#else
                                 SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
#endif
    if (!s_window) {
        PC_LOG( "PC_Gpu: could not open a window: %s\n", SDL_GetError());
        return 0;
    }
    s_winW = width; s_winH = height;   /* the real (scaled) window size, for PC_GpuGetWindowSize */
#ifndef __vita__
    if (g_vhFullscreen)                /* apply the persisted fullscreen preference at startup */
        SDL_SetWindowFullscreen(s_window, SDL_WINDOW_FULLSCREEN_DESKTOP);
#endif
#if defined(__APPLE__) || defined(__vita__)
    {
        SDL_RendererInfo info;
        SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
#ifdef __vita__
#ifdef VH_VITAGL
        s_renderer = VglStart();
#else
        s_renderer = SDL_CreateRenderer(s_window, -1, SDL_RENDERER_ACCELERATED);
#endif
#else
        int i, metalDriver = -1;
        for (i = 0; i < SDL_GetNumRenderDrivers(); i++) {
            if (SDL_GetRenderDriverInfo(i, &info) == 0 && info.name && strcmp(info.name, "metal") == 0) {
                metalDriver = i;
                break;
            }
        }
        if (metalDriver >= 0)
            s_renderer = SDL_CreateRenderer(s_window, metalDriver, SDL_RENDERER_ACCELERATED);
#endif
        if (!s_renderer) {
            PC_LOG( "PC_Gpu: SDL renderer unavailable: %s\n", SDL_GetError());
            SDL_DestroyWindow(s_window); s_window = NULL; return 0;
        }
#ifndef VH_VITAGL
        if (SDL_GetRendererInfo(s_renderer, &info) == 0)
            PC_LOG( "PC_Gpu: presentation renderer=%s\n", info.name);
#endif
#ifdef VH_VITA_GPU
        PC_VitaGpuInit(s_renderer);
#endif
    }
#else
    s_glCtx = SDL_GL_CreateContext(s_window);
    if (!s_glCtx) {
        /* The window opened, so a display exists and SDL is fine -- the DRIVER refused a GL
         * context. That is a different report from the no-display case above, and telling them
         * apart is the whole diagnosis when a user says "it starts but nothing appears". */
        PC_LOG( "PC_Gpu: OpenGL context creation failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(s_window); s_window = NULL; return 0;
    }
    /* Explicitly OFF: the game's own VSync() (src/libetc.c) already paces frames in software to the
     * hardware's ~60Hz, and a driver-side swap wait would stack a second wait on top of it at an
     * unpredictable point in the frame. See docs/performance.md, "Frame pacing and the display path". */
    SDL_GL_SetSwapInterval(0);
    /* Name the GL driver in the log, mirroring the Metal branch's "presentation renderer=" line: every
     * "black screen" / "slow on my machine" report needs it, and it makes the renderer actually in use
     * visible instead of assumed (see the swap-interval note above). */
    {
        const GLubyte *ven = glGetString(GL_VENDOR);
        const GLubyte *ren = glGetString(GL_RENDERER);
        const GLubyte *ver = glGetString(GL_VERSION);
        PC_LOG( "PC_Gpu: GL vendor=%s renderer=%s version=%s\n",
                ven ? (const char *)ven : "unknown",
                ren ? (const char *)ren : "unknown",
                ver ? (const char *)ver : "unknown");
    }
    glViewport(0, 0, width, height);
#endif
    return 1;
}

/* Report the actual window size (native 320x240 * VH_SCALE) and the scale factor used, so callers
 * (e.g. the bootstrap log) don't have to re-derive VH_SCALE or duplicate its clamping. Any out-ptr
 * may be NULL. Valid only after a successful PC_GpuInit; zero-initialised otherwise. */
void PC_GpuGetWindowSize(int *w, int *h, int *scale) {
    if (w)     *w = s_winW;
    if (h)     *h = s_winH;
    if (scale) *scale = g_vhScale;
}

/* Modal error dialog for fatal, user-actionable failures (PC_FatalDiscError). SDL allows it at ANY
 * time, even before SDL_Init -- disc validation fails before the window exists. A double-click launch
 * shows this instead of dying silently; headless runs (SDL_VIDEODRIVER=dummy) get an ignored error. */
void PC_ShowErrorBox(const char *title, const char *body) {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title, body, NULL);
}

/* OS-agnostic online CPU count for the threaded rasterizer -- see pc_platform.h. SDL abstracts the
 * per-platform query (sysconf on POSIX, GetSystemInfo on Windows), so libgpu.c stays SDL-free and
 * needs no #ifdef. Never returns < 1. */
int PC_CpuCount(void) {
#ifdef __vita__
    return 1;
#else
    int n = SDL_GetCPUCount();
    return (n > 0) ? n : 1;
#endif
}

/* Options-overlay setters. The present path already re-letterboxes to any window size each frame,
 * so these just resize / toggle the window -- no render changes. */
void PC_GpuSetScale(int scale) {
#ifndef __vita__
    if (scale < 1) { scale = 1; } if (scale > 8) { scale = 8; }
    g_vhScale = scale;
    s_winW = 320 * scale;   /* native 320x240 framebuffer * scale (see PC_GpuInit) */
    s_winH = 240 * scale;
    /* Resize the windowed size. While fullscreen this has no visible effect; it takes hold when
     * fullscreen is turned back off (SDL restores this size). */
    if (s_window && !g_vhFullscreen) SDL_SetWindowSize(s_window, s_winW, s_winH);
#endif
}

void PC_GpuSetFullscreen(int on) {
#ifndef __vita__
    g_vhFullscreen = on ? 1 : 0;
    if (!s_window) return;
    SDL_SetWindowFullscreen(s_window, g_vhFullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
    if (!g_vhFullscreen) SDL_SetWindowSize(s_window, s_winW, s_winH);   /* restore the windowed scale */
#endif
}

/* Fullscreen movie (MDEC/FMV) overlay. When a .STR movie is playing, libcd decodes each frame
 * to a 320x240 BGR555 buffer and registers it here; PC_GpuPresent then shows that instead of the
 * VRAM region, sidestepping the movie's 24bpp VRAM packing (the present path reads 16bpp only). */
static const unsigned short *s_movieOverlay = NULL;
static const unsigned char  *s_movieOverlayRGB = NULL;   /* HD video: direct RGB24 (w*h*3, top-down) */
static int s_movieOvW = 0, s_movieOvH = 0;
void PC_GpuSetMovieOverlay(const unsigned short *bgr555, int w, int h) {
#ifdef VH_VITA_H264
    if (!bgr555) PC_GpuVitaMovieClear();
#endif
    s_movieOverlay = bgr555; s_movieOverlayRGB = NULL; s_movieOvW = w; s_movieOvH = h;
}
/* Pump + drain SDL events -- SDL_QUIT (close button / Ctrl+C) exits immediately; Escape asks first
 * via the overlay's quit confirm (PC_OverlayRequestQuit). Polling also refreshes
 * SDL_GetKeyboardState for PadRead; called from the present path AND every VSync. */
void PC_GpuPumpEvents(void) {
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_QUIT) {
            exit(0);
        } else if (ev.type == SDL_KEYDOWN && ev.key.keysym.sym == SDLK_ESCAPE && ev.key.repeat == 0) {
            PC_OverlayRequestQuit();
        }
    }
}

/* HD FMV: present a decoded HD frame directly at 24-bit (no 15-bit banding). Mutually exclusive with
 * the native BGR555 overlay; the frame is scaled to the window aspect-preserved like the native one. */
void PC_GpuSetMovieOverlayRGB(const unsigned char *rgb, int w, int h) {
    s_movieOverlayRGB = rgb; s_movieOverlay = NULL; s_movieOvW = w; s_movieOvH = h;
}

/* VH_PRESENT_TIME=1: phase timing for the present path (convert / OSD / host submit+present), mean over
 * 120-frame windows -- the raster has VH_RASTER_TIME, this is its display-side counterpart. */
static double presentNowMs(void) {
    return (double)SDL_GetPerformanceCounter() * 1000.0 / (double)SDL_GetPerformanceFrequency();
}

#ifdef __vita__
static int VitaLockPresentTexture(int w, int h) {
    void *pixels;
    if (!s_presentTexture || s_textureW != w || s_textureH != h) {
        if (s_presentTexture) SDL_DestroyTexture(s_presentTexture);
        s_presentTexture = SDL_CreateTexture(s_renderer, SDL_PIXELFORMAT_ABGR8888,
                                             SDL_TEXTUREACCESS_STREAMING, w, h);
        if (!s_presentTexture) return 0;
        s_textureW = w;
        s_textureH = h;
        SDL_SetTextureBlendMode(s_presentTexture, SDL_BLENDMODE_NONE);
        SDL_SetTextureScaleMode(s_presentTexture, SDL_ScaleModeNearest);
    }
    if (SDL_LockTexture(s_presentTexture, NULL, &pixels, &s_texturePitch) != 0) return 0;
    s_rgbaScratch = pixels;
    return 1;
}

#ifdef __ARM_NEON
static inline uint8x8_t VitaExpand5(uint16x8_t channels) {
    uint8x8_t bytes = vmovn_u16(vandq_u16(channels, vdupq_n_u16(31)));
    return vorr_u8(vshl_n_u8(bytes, 3), vshr_n_u8(bytes, 2));
}
#endif

static int VitaConvertRow(const unsigned short *src, unsigned char *dst, int w) {
    int x = 0;
#ifdef __ARM_NEON
    for (; x + 8 <= w; x += 8) {
        uint16x8_t bgr = vld1q_u16(src + x);
        uint8x8x4_t rgba;
        rgba.val[0] = VitaExpand5(bgr);
        rgba.val[1] = VitaExpand5(vshrq_n_u16(bgr, 5));
        rgba.val[2] = VitaExpand5(vshrq_n_u16(bgr, 10));
        rgba.val[3] = vdup_n_u8(255);
        vst4_u8(dst + 4 * x, rgba);
    }
#endif
    return x;
}
#endif

#ifdef VH_VITA_H264
static SDL_Texture *s_movieNV12;
static int s_nvW, s_nvH, s_nvReady;

int PC_GpuVitaMovieUpload(const unsigned char *nv12, int w, int h) {
    PcProfileTime timer = PC_PROFILE_START();
    int ok;
#ifdef VH_VITA_FAST_GAMEPLAY
    if (!PC_VitaGpuPrepareDisplay()) return 0;
#endif
    if (!s_renderer) return 0;
    if (!s_movieNV12 || s_nvW != w || s_nvH != h) {
        SDL_RendererInfo info;
        int nativeNV12 = 0;
        if (!SDL_GetRendererInfo(s_renderer, &info) && (info.flags & SDL_RENDERER_ACCELERATED))
            for (unsigned i = 0; i < info.num_texture_formats; i++)
                nativeNV12 |= info.texture_formats[i] == SDL_PIXELFORMAT_NV12;
        if (!nativeNV12) {
            PC_LOG("[h264] display backend has no native NV12 texture format\n");
            return 0;
        }
        PC_GpuVitaMovieClear();
        s_movieNV12 = SDL_CreateTexture(s_renderer, SDL_PIXELFORMAT_NV12,
                                        SDL_TEXTUREACCESS_STREAMING, w, h);
        s_nvW = w;
        s_nvH = h;
    }
#ifdef VH_VITA_GPU
    else if (s_nvReady && !PC_VitaGpuSyncMovieUpload(s_renderer)) return 0;
#endif
    ok = s_movieNV12 &&
         SDL_UpdateNVTexture(s_movieNV12, NULL, nv12, w, nv12 + w * h, w) == 0;
    if (ok) s_nvReady = 1;
    else PC_LOG( "[h264] NV12 texture upload failed: %s\n", SDL_GetError());
    PC_PROFILE_END(PCP_UPLOAD, timer);
    return ok;
}

void PC_GpuVitaMovieClear(void) {
    s_nvReady = 0;
    if (s_movieNV12) SDL_DestroyTexture(s_movieNV12);
    s_movieNV12 = NULL;
}

static int PresentVitaMovie(void) {
    PcProfileTime timer;
    int w = 960, h = 544;
    SDL_Rect dst;
    if (!s_nvReady || PC_OverlayIsOpen()) return 0;
    timer = PC_PROFILE_START();
    SDL_GetRendererOutputSize(s_renderer, &w, &h);
    dst.h = h;
    dst.w = (h * s_nvW + s_nvH / 2) / s_nvH;
    if (dst.w > w) {
        dst.w = w;
        dst.h = (w * s_nvH + s_nvW / 2) / s_nvW;
    }
    dst.x = (w - dst.w) / 2;
    dst.y = (h - dst.h) / 2;
    SDL_SetRenderDrawColor(s_renderer, 0, 0, 0, 255);
    if (SDL_RenderClear(s_renderer) || SDL_RenderCopy(s_renderer, s_movieNV12, NULL, &dst)) {
        PC_VitaVideoPresentFailed();
        PC_PROFILE_END(PCP_PRESENT, timer);
        return 0;
    }
#ifdef VH_VITA_WIDESCREEN
    PC_VitaWidePresentBlocked("FMV uses its original aspect");
#endif
#ifdef VH_VITA_DIAGNOSTICS
    PC_GpuDrawSlowOverlay(s_renderer);
#endif
    SDL_RenderPresent(s_renderer);
    PC_VitaVideoPresented();
#ifdef VH_SPU_ASYNC
    PC_MulticorePresented();
#endif
    PC_PROFILE_END(PCP_PRESENT, timer);
    return 1;
}
#endif

void PC_GpuPresent(unsigned short *vram, int vramW, int vramH,
                    int x, int y, int w, int h) {
    int px, py;
    static int s_ptTime = -1; static double s_ptConv, s_ptOsd, s_ptPresent; static unsigned s_ptN;
    double pt0 = 0, pt1 = 0, pt2 = 0, pt3 = 0;
    PcProfileTime profileStart;
    (void)vramH;
#ifdef VH_VITA_RC1
    if (PC_BattleSpeedSkipPresent()) return;
#endif

#if defined(__APPLE__) || defined(__vita__)
    if (!s_window || !s_renderer) return; /* headless: no-op */
#else
    if (!s_window || !s_glCtx) return; /* headless: no-op */
#endif
#ifdef VH_VITA_FAST_GAMEPLAY
    if (!PC_VitaGpuPrepareDisplay()) return;
#endif
    if (s_ptTime < 0) s_ptTime = getenv("VH_PRESENT_TIME") ? 1 : 0;
    if (s_ptTime) pt0 = presentNowMs();

    /* A movie is playing -> present its decoded frame as a fullscreen overlay (native BGR555, or HD
     * RGB24). With subtitle cues loaded the native frame presents at 4x (nearest-neighbour) so the wide
     * font has pixels to land on; the cue set is fixed at PC_MovieSubsOpen, so the factor never flips. */
    int msubs = PC_MovieSubsLoaded() ? 4 : 1;
    if ((s_movieOverlay || s_movieOverlayRGB) && s_movieOvW > 0 && s_movieOvH > 0) {
        vram = (unsigned short *)s_movieOverlay;   /* NULL on the RGB path (used only by the BGR555 convert) */
        vramW = s_movieOvW; x = 0; y = 0;
        if (s_movieOverlay) { w = s_movieOvW * msubs; h = s_movieOvH * msubs; }
        else                { w = s_movieOvW;         h = s_movieOvH;         }
    }

    /* Drain the SDL event queue so the process is actually closeable -- see PC_GpuPumpEvents. */
    PC_GpuPumpEvents();
#ifdef VH_VITA_H264
    if (PresentVitaMovie()) return;
#endif

    if (w <= 0 || h <= 0) return;

#ifdef VH_VITA_GPU
    if (!s_movieOverlay && !s_movieOverlayRGB && vramW == PC_GPU_VRAM_W && vramH == PC_GPU_VRAM_H) {
        RECT display = {x, y, w, h};
        if (!PC_OverlayIsOpen() && PC_VitaGpuPresent(&display)) return;
        PC_VitaGpuAccess(&display, 0);
    }
#endif
#ifdef VH_VITA_WIDESCREEN
    if (s_movieOverlay || s_movieOverlayRGB) PC_VitaWidePresentBlocked("FMV uses its original aspect");
    else if (PC_OverlayIsOpen()) PC_VitaWidePresentBlocked("options overlay");
#endif

#ifdef __vita__
    profileStart = PC_PROFILE_START();
    if (!VitaLockPresentTexture(w, h)) {
        static int warned;
        if (!warned) {
            warned = 1;
            PC_LOG( "PC_Gpu: could not lock/create presentation texture: %s\n", SDL_GetError());
        }
        PC_PROFILE_END(PCP_UPLOAD, profileStart);
        return;
    }
    PC_PROFILE_END(PCP_UPLOAD, profileStart);
#else
    if (s_scratchCap < w * h * 3) {
        free(s_rgbaScratch);
        s_rgbaScratch = malloc((size_t)w * h * 3);
        s_scratchCap = w * h * 3;
    }
    if (!s_rgbaScratch) return;
#endif

    profileStart = PC_PROFILE_START();
    if (s_movieOverlayRGB) {
        /* HD FMV: already RGB24 -- just flip rows to match the BGR555 path's vertical flip (glRasterPos
         * draws bottom-up). One memcpy per row. */
        for (py = 0; py < h; py++) {
            const unsigned char *src = s_movieOverlayRGB + py * w * 3;
            unsigned char *out = PresentPixel(w, h, 0, py);
#ifdef __vita__
            for (px = 0; px < w; px++, src += 3, out += 4) {
                out[0] = src[0]; out[1] = src[1]; out[2] = src[2]; out[3] = 255;
            }
#else
            memcpy(out, src, (size_t)w * 3);
#endif
        }
    } else {
    /* mshift: with subtitles, the native-movie overlay presents at 4x (w/h were scaled above),
     * so the source sample shifts back -- nearest-neighbour, pixels unchanged. 0 for the
     * cueless movie present and the normal VRAM present. */
    int mshift = (s_movieOverlay != NULL && msubs == 4) ? 2 : 0;
    for (py = 0; py < h; py++) {
        const unsigned short *row = vram + (y + (py >> mshift)) * vramW + x;
        px = 0;
#ifdef __vita__
        if (!mshift) px = VitaConvertRow(row, PresentPixel(w, h, 0, py), w);
#endif
        for (; px < w; px++) {
            unsigned short c = row[px >> mshift];
            unsigned char *out = PresentPixel(w, h, px, py);
            /* 5-bit -> 8-bit by BIT-REPLICATION ((v<<3)|(v>>2)), matching real hardware and
             * DuckStation: a full channel (31) maps to 255, not 248. Screen-output only -- the
             * internal render (s_vram, UnpackColor, blends) stays native 5-bit. */
            int r5 = c & 0x1F, g5 = (c >> 5) & 0x1F, b5 = (c >> 10) & 0x1F;
            out[0] = (unsigned char)((r5 << 3) | (r5 >> 2));
            out[1] = (unsigned char)((g5 << 3) | (g5 >> 2));
            out[2] = (unsigned char)((b5 << 3) | (b5 >> 2));
#ifdef __vita__
            out[3] = 255;
#endif
        }
    }
    }

    /* Langpack movie subtitles: paint each active cue's opaque cover over the burned-in text region,
     * then the translated text centered inside it. Cue coordinates are native 320x240; the scratch is
     * at the movie's own resolution (native x4 or HD), so rects scale. Inert unless cues are loaded. */
    if (s_movieOverlay || s_movieOverlayRGB) {
        const PC_MovieCue *cues[2];
        int nc = PC_MovieSubsActive(cues, 2), ci;
        for (ci = 0; ci < nc; ci++) {
            const PC_MovieCue *c = cues[ci];
            /* Scale via the rect's far edge, not its width: independent floors would leave the
             * cover up to 1px short of the burned-in text on frames that are not an exact
             * multiple of 320x240 (an HD pack video can decode at any size). */
            int sx = c->x * w / 320, sy = c->y * h / 240;
            int sw = (c->x + c->w) * w / 320 - sx, sh = (c->y + c->h) * h / 240 - sy;
            ovlFillRect(w, h, sx, sy, sw, sh, 0, 0, 0, 255);
            subsDrawCueText(w, h, sx, sy, sw, sh, c->lineCount, c->lines);
        }
    }

    if (s_ptTime) pt1 = presentNowMs();

    {
        static int s_osdEnabled = -1;
        if (s_osdEnabled < 0) s_osdEnabled = (getenv("VH_CAM_OSD") != NULL) ? 1 : 0;
        if (s_osdEnabled && g_camOsdText[0]) osdDrawText(w, h, 2, 2, 1, g_camOsdText, 0x20, 0xFF, 0x20, 1);
    }

    /* Battle fast-forward readout. PC_BattleSpeedGet() returns 1 outside a battle, so the
     * "BATTLE SPEED X2" tag only shows while fast-forward is active. Uppercase (the OSD font has no
     * lowercase glyphs). Top-right, scale 2. */
    {
        extern int PC_BattleSpeedGet(void);
        int spd = PC_BattleSpeedGet();
        if (spd > 1) {
            static const char lbl[] = "BATTLE SPEED X";
            char buf[sizeof(lbl) + 1];
            int i = 0;
            for (; lbl[i]; i++) buf[i] = lbl[i];
            buf[i++] = (char)('0' + spd);
            buf[i] = '\0';
            osdDrawText(w, h, w - i * 6 * 2 - 4, 4, 2, buf, 0xFF, 0xFF, 0xFF, 0); /* white, transparent bg */
        }
    }

#ifdef VH_VITA_DIAGNOSTICS
    const char *slow = PC_ProfileSlowOverlay();
#ifdef VH_VITA_RELEASE
    if (g_vhReleaseVerbose || g_pcProfile) {
#endif
    osdDrawText(w, h, 4, 4, 1, PC_VitaGpuBlendActive() ? "BLEND ON" : "BLEND OFF", 255, 235, 140, 1);
    if (slow) osdDrawText(w, h, 4, 14, 1, slow, 255, 235, 140, 1);
#ifdef VH_VITA_RELEASE
    }
#endif
#endif
    if (PC_OverlayIsOpen()) PC_GpuDrawOverlay(w, h);   /* options overlay, on top */
    PC_PROFILE_END(PCP_CONVERT, profileStart);
#ifdef __vita__
    profileStart = PC_PROFILE_START();
    SDL_UnlockTexture(s_presentTexture);
    s_rgbaScratch = NULL;
    PC_PROFILE_END(PCP_UPLOAD, profileStart);
#endif
    profileStart = PC_PROFILE_START();

    /* Scale the native w*h framebuffer up to fill the current window, preserving
     * the source aspect ratio (letterboxed with black bars). Recomputed every
     * frame so window resize/maximise is handled without extra event plumbing. */
    {
        int winW = w, winH = h, vpW, vpH, vpX, vpY;
        float srcAspect = (float)w / (float)h;
#if defined(__APPLE__) || defined(__vita__)
        SDL_Rect dst;
        SDL_GetRendererOutputSize(s_renderer, &winW, &winH);
#else
        SDL_GL_GetDrawableSize(s_window, &winW, &winH);
#endif
        if (winW < 1) winW = 1;
        if (winH < 1) winH = 1;
        vpW = winW;
        vpH = (int)(winW / srcAspect + 0.5f);
        if (vpH > winH) { vpH = winH; vpW = (int)(winH * srcAspect + 0.5f); }
        vpX = (winW - vpW) / 2;
        vpY = (winH - vpH) / 2;

#ifdef __APPLE__
        PC_PROFILE_END(PCP_PRESENT, profileStart);
        profileStart = PC_PROFILE_START();
        if (!s_presentTexture || s_textureW != w || s_textureH != h) {
            if (s_presentTexture) SDL_DestroyTexture(s_presentTexture);
            s_presentTexture = SDL_CreateTexture(s_renderer, SDL_PIXELFORMAT_RGB24,
                                                  SDL_TEXTUREACCESS_STREAMING, w, h);
            s_textureW = w; s_textureH = h;
            if (!s_presentTexture) {
                PC_LOG( "PC_Gpu: could not create SDL presentation texture: %s\n", SDL_GetError());
                return;
            }
            SDL_SetTextureScaleMode(s_presentTexture, SDL_ScaleModeNearest);
        }
        SDL_UpdateTexture(s_presentTexture, NULL, s_rgbaScratch, w * 3);
        PC_PROFILE_END(PCP_UPLOAD, profileStart);
        profileStart = PC_PROFILE_START();
#endif
#if defined(__APPLE__) || defined(__vita__)
        SDL_SetRenderDrawColor(s_renderer, 0, 0, 0, 255);
        SDL_RenderClear(s_renderer);
        dst.x = vpX; dst.y = vpY; dst.w = vpW; dst.h = vpH;
#ifdef __vita__
        if (SDL_RenderCopy(s_renderer, s_presentTexture, NULL, &dst) && s_movieOverlay) {
            PC_PROFILE_END(PCP_PRESENT, profileStart);
            return;
        }
#else
        /* s_rgbaScratch is bottom-up to preserve the original GL path and overlay addressing. */
        SDL_RenderCopyEx(s_renderer, s_presentTexture, NULL, &dst, 0.0, NULL, SDL_FLIP_VERTICAL);
#endif
#else
        glViewport(0, 0, winW, winH);
        glClear(GL_COLOR_BUFFER_BIT);          /* black letterbox bars */
        glViewport(vpX, vpY, vpW, vpH);
        glPixelZoom((float)vpW / (float)w, (float)vpH / (float)h);
        glRasterPos2f(-1.0f, -1.0f);           /* bottom-left of the viewport */
        glDrawPixels(w, h, GL_RGB, GL_UNSIGNED_BYTE, s_rgbaScratch);
#endif
    }
    if (s_ptTime) pt2 = presentNowMs();
#if defined(__APPLE__) || defined(__vita__)
#ifdef VH_SPU_ASYNC
    DrawMulticoreOverlay(s_renderer);
#endif
#ifdef VH_VITA_WIDESCREEN
    DrawWideOverlay(s_renderer);
#endif
#ifdef VH_VITA_RELEASE
    DrawReleaseFPS(s_renderer);
#endif
#ifdef VH_VITA_RC1
    if (!s_movieOverlay && !s_movieOverlayRGB) PC_DrawBattleSpeedBadge();
#endif
    SDL_RenderPresent(s_renderer);
#ifdef VH_SPU_ASYNC
    PC_MulticorePresented();
#endif
#else
    SDL_GL_SwapWindow(s_window);
#endif
    if (s_movieOverlay) PC_CdMoviePresented();
    PC_PROFILE_END(PCP_PRESENT, profileStart);
    if (s_ptTime) {
        pt3 = presentNowMs();
        s_ptConv += pt1 - pt0; s_ptOsd += pt2 - pt1; s_ptPresent += pt3 - pt2;
        if (++s_ptN >= 120) {
            PC_LOG( "[present] convert=%.2f osd+ovl=%.2f submit+present=%.2f total=%.2f ms/frame (%u frames)\n",
                    s_ptConv / s_ptN, s_ptOsd / s_ptN, s_ptPresent / s_ptN,
                    (s_ptConv + s_ptOsd + s_ptPresent) / s_ptN, s_ptN);
            s_ptConv = s_ptOsd = s_ptPresent = 0; s_ptN = 0;
        }
    }
}
