/* Exercise the production OT decoder and thread handoff without a GXM device. */
#include "libgpu.c"
#include <assert.h>

int main(void) {
    DRAWENV env = {.clip = {0, 16, 320, 240}, .ofs = {0, 16}};
    unsigned int ot[3];
    POLY_FT4 polygon = {.x0 = -7, .y0 = 10, .x1 = 8, .y1 = 10,
                        .x2 = -7, .y2 = 24, .x3 = 8, .y3 = 24,
                        .tpage = 0x75, .clut = 0x7d28};
    DR_MODE mode;
    SPRT sprite = {.x0 = 310, .y0 = 230, .w = 20, .h = 24, .u0 = 240, .clut = 0x7e28};
    SetPolyFT4(&polygon);
    setSemiTrans(&polygon, 1);
    SetSprt(&sprite);
    SetDrawMode(&mode, 0, 1, 0x55, &(RECT){16, 24, 64, 128});
    assert(SDL_Init(SDL_INIT_TIMER) == 0);
    assert(SDL_setenv("VH_RENDER_WORKER", "1", 1) == 0);
    for (unsigned frame = 0; frame < 80; ++frame) {
        ClearOTag(ot, 3);
        AddPrim(ot + 2, &sprite);
#ifdef VH_VITA_WIDESCREEN
        PC_VitaWideAddWorldPrim(ot + 1, &polygon);
#else
        AddPrim(ot + 1, &polygon);
#endif
        AddPrim(ot, &mode);
        VitaDrawPlan plan = VitaPlan(ot[0], &env, 0);
        assert(DecodeVitaDraw(&plan) == VITA_GPU_OK);
        assert(plan.count == 2 && plan.page == 0x55 && plan.translucent == 1);
        assert(s_vitaCommands[1].ctx.dither == 1 && s_vitaCommands[1].page == mode.tpage);
        assert(s_vitaCommands[0].left == -8 && s_vitaCommands[0].top == 25);
        VitaRenderDispatch(VitaPlan(ot[0], &env, 0));
        assert(s_renderPrep.pending);
        VitaRenderJoin();
        assert(s_renderPrep.plan.result == VITA_GPU_OK);
        assert(s_renderPrep.plan.count == plan.count && s_renderPrep.plan.translucent == plan.translucent);
        assert(s_vitaCommands[0].type == PC_GPU_PRIM_POLY_FT4 && s_vitaCommands[0].abr == 3);
#ifdef VH_VITA_WIDESCREEN
        assert(s_vitaCommands[0].world == 1 && s_vitaCommands[1].world == 0);
#endif
        assert(s_vitaCommands[0].left == -8 && s_vitaCommands[0].top == 25);
        assert(s_vitaCommands[1].ctx.twMaskX == plan.ctx.twMaskX && s_vitaCommands[1].page == mode.tpage);
    }
    VitaRenderDispatch(VitaPlan(ot[0], &env, 0));
    PC_OtResetTokens();
    assert(!s_renderPrep.pending && s_renderPrep.plan.result == VITA_GPU_OK);
    VitaRenderDispatch(VitaPlan(PC_OT_MAX_TOKENS, &env, 0));
    VitaRenderJoin();
    assert(s_renderPrep.plan.result == VITA_GPU_PACKET);
    VitaRenderShutdown();
    SDL_Quit();
    puts("Vita OT worker order, geometry bounds, draw mode, malformed input and shutdown PASS");
    return 0;
}
