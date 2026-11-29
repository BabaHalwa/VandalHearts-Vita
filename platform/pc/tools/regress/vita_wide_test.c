#include "pc_vita_wide_geometry.h"
#include "pc_vita_wide_pack.h"
#include <SDL2/SDL.h>
#include <assert.h>
#include <stdio.h>

static SDL_Surface *Surface(int w, int h) {
    SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_RGBA32);
    assert(surface);
    return surface;
}

static void DrawSquare(SDL_Renderer *renderer, int x, int y, SDL_Color color) {
    static const SDL_FPoint corners[] = {{0,0},{16,0},{0,16},{16,0},{0,16},{16,16}};
    SDL_Vertex vertices[6];
    for (unsigned i = 0; i < 6; i++) {
        /* Software equivalent of the 320x240 affine shader in the 854x480 viewport. */
        float px = PC_VitaWideShaderX(x + corners[i].x) * WIDE_WIDTH / 320.0f;
        float expected = (x + corners[i].x) * 2 + WIDE_WING;
        assert(px > expected - 0.001f && px < expected + 0.001f);
        /* SDL's software driver truncates its point input to an integer. */
        vertices[i] = (SDL_Vertex){{(int)(px + 0.5f), (y + corners[i].y) * 2}, color, {0,0}};
    }
    assert(SDL_RenderGeometry(renderer, NULL, vertices, 6, NULL, 0) == 0);
}

static int Channel(const SDL_Surface *surface, int x, int y, int c) {
    return ((const unsigned char *)surface->pixels)[y * surface->pitch + 4 * x + c];
}

static void CheckPacked(int scale) {
    int wing = PC_VitaWideWingPixels(scale);
    SDL_Vertex tri[] = {{{-20,0},{1,2,3,4},{0,0}},
                        {{340,0},{1,2,3,4},{1,0}},
                        {{160,100},{1,2,3,4},{0.5f,1}}};
    SDL_Vertex out[9];
    for (int side = 0; side < 2; side++) {
        int n = PC_WidePackTriangle(tri, out, 9, scale, wing, side);
        assert(n == 3);
        for (int i = 0; i < n; i++) {
            float worldX = out[i].position.x * (wing / (160.0f * scale)) -
                           (side ? wing / (float)scale - 320.0f : wing / (float)scale);
            float expected = (worldX + 20.0f) / 360.0f;
            assert(out[i].position.x >= (side ? 159.999f : 0.0f));
            assert(out[i].position.x <= (side ? 320.001f : 160.001f));
            assert(out[i].tex_coord.x > expected - 0.0001f && out[i].tex_coord.x < expected + 0.0001f);
            assert(out[i].color.r == 1 && out[i].color.g == 2 && out[i].color.b == 3 && out[i].color.a == 4);
        }
        assert(PC_WidePackTriangle(tri, out, 2, scale, wing, side) == -1);
    }
    /* The map's twelve tiles plus the predecessor cover either aperture at every scroll phase. */
    for (int scroll = 0; scroll < 128; scroll++) {
        assert(PC_VitaWidePanoramaFirst(-scroll));
        assert(!PC_VitaWidePanoramaFirst(128 - scroll));
        assert(-scroll - 128 <= -wing / (float)scale);
        assert(512 - scroll >= 320 + wing / (float)scale);
    }
}

static int SamplePanoramaU(int x, int span, int fixed) {
    enum { ONE = 4096, PERIOD = WIDE_PANORAMA_PERIOD * ONE };
    int shift = fixed ? PC_VitaPanoramaUvShift(span, ONE) : 0;
    int origin = fixed ? 0 : ONE / 2;
    int local = (x - origin) % PERIOD;
    if (local < 0) local += PERIOD;
    return (ONE / 2 - shift + local * span / WIDE_PANORAMA_PERIOD) / ONE;
}

static void CheckPanoramaBoundary(void) {
    enum { ONE = 4096 };
    unsigned oldEscapes = 0;
    for (int phase = 0; phase < WIDE_PANORAMA_PERIOD; phase++) {
        for (int span = 127; span <= 128; span++) {
            for (int x = 0; x < 320; x++) {
                int sample = (x + phase) * ONE + ONE / 2;
                assert(SamplePanoramaU(sample, span, 0) == SamplePanoramaU(sample, span, 1));
            }
            for (int x = 0; x < WIDE_WIDTH; x++) {
                int sample = (2 * x + 1) * (ONE / 4) - WIDE_WING * (ONE / 2) + phase * ONE;
                if (SamplePanoramaU(sample, span, 0) == WIDE_PANORAMA_PERIOD) oldEscapes++;
                assert(SamplePanoramaU(sample, span, 1) < WIDE_PANORAMA_PERIOD);
            }
        }
    }
    assert(oldEscapes > 0);
}

int main(void) {
    CheckPanoramaBoundary();
    CheckPacked(2);
    CheckPacked(1);
    assert(PC_VitaWideHitsWing(-30, 20, -10, 30));
    assert(PC_VitaWideHitsWing(340, 20, 365, 30));
    assert(PC_VitaWideHitsWing(315, 20, 330, 30));
    assert(!PC_VitaWideHitsWing(1, 20, 319, 30));
    assert(!PC_VitaWideHitsWing(-70, 20, -55, 30));
    assert(!PC_VitaWideHitsWing(374, 20, 390, 30));
    assert(!PC_VitaWideHitsWing(340, 240, 365, 260));
    assert(WIDE_DST_CENTER * 480 == WIDE_DST_H * 640);
    SDL_Surface *wide = Surface(WIDE_WIDTH, WIDE_HEIGHT);
    SDL_Renderer *r = SDL_CreateSoftwareRenderer(wide);
    assert(r);
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    assert(!SDL_RenderClear(r));
    DrawSquare(r, -36, 16, (SDL_Color){255,0,0,255});
    DrawSquare(r, 152, 16, (SDL_Color){0,0,255,255});
    DrawSquare(r, 342, 16, (SDL_Color){0,255,0,255});
    SDL_RenderPresent(r);
    assert(Channel(wide, 51, 48, 0) == 255 && Channel(wide, 427, 48, 2) == 255 &&
           Channel(wide, 807, 48, 1) == 255);
    for (int color = 0; color < 3; ++color) {
        int width = 0;
        for (int x = 0; x < WIDE_WIDTH; ++x) width += Channel(wide, x, 48, color) == 255;
        assert(width == 32);
    }
    SDL_DestroyRenderer(r);

    SDL_Surface *center = Surface(640, 480), *panel = Surface(WIDE_PANEL_W, WIDE_PANEL_H);
    assert(!SDL_FillRect(center, NULL, SDL_MapRGBA(center->format, 0, 0, 64, 255)));
    SDL_Rect top = {0,0,640,4}, bottom = {0,476,640,4};
    assert(!SDL_FillRect(center, &top, SDL_MapRGBA(center->format, 0, 0, 128, 255)));
    assert(!SDL_FillRect(center, &bottom, SDL_MapRGBA(center->format, 0, 0, 192, 255)));
    SDL_Rect leftSrc = {0,0,WIDE_WING,WIDE_HEIGHT}, rightSrc = {747,0,WIDE_WING,WIDE_HEIGHT};
    SDL_Rect left = {0,WIDE_DST_Y,WIDE_DST_WING,WIDE_DST_H};
    SDL_Rect mid = {WIDE_DST_WING,WIDE_DST_Y,WIDE_DST_CENTER,WIDE_DST_H};
    SDL_Rect right = {WIDE_PANEL_W-WIDE_DST_WING,WIDE_DST_Y,WIDE_DST_WING,WIDE_DST_H};
    assert(!SDL_BlitScaled(wide, &leftSrc, panel, &left));
    assert(!SDL_BlitScaled(wide, &rightSrc, panel, &right));
    assert(!SDL_BlitScaled(center, NULL, panel, &mid));
    assert(Channel(panel, 58, 55, 0) == 255 && Channel(panel, 907, 55, 1) == 255);
    assert(Channel(panel, 480, 55, 2) == 64);
    assert(Channel(panel, 480, WIDE_DST_Y, 2) == 128);
    assert(Channel(panel, 480, WIDE_DST_Y + WIDE_DST_H - 1, 2) == 192);
    assert(Channel(center, 320, 40, 2) == 64);
    SDL_FreeSurface(panel);
    SDL_FreeSurface(center);
    SDL_FreeSurface(wide);
    puts("Wide projection, both offscreen wings, equal pixel scale and uncropped 4:3 center PASS");
    return 0;
}
