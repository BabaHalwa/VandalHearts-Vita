/* Exercise the production OT decoder and thread handoff without a GXM device. */
#include "libgpu.c"
#include <assert.h>

#ifdef VH_VITA_60FPS
int g_pcTargetFps = 60;
int PC_FpsOutOfTime(void) { return 0; }
int TrcBenchActive(void) { return 0; }
int TrcRecording(void) { return 0; }
int TrcReplaying(void) { return 0; }
int TrcPatchPolicy(void) { return 0; }
int PC_VitaGpuStableSource(int page, int clut) { (void)page; (void)clut; return 1; }

#ifdef VH_VITA_RC1
static void CheckDensePlan(void) {
    s_drawEnv.clip = (RECT){0, 16, 320, 240};
    VitaDrawPlan plan = {.ctx = {.clipX = 0, .clipY = 272, .clipW = 320, .clipH = 240},
                         .count = 128, .translucent = 128};
    for (int i = 0; i < plan.count; ++i)
        s_vitaCommands[i] = (VitaDrawCommand){.left = 8, .top = 280, .right = 40, .bottom = 300,
                                             .textured = 1, .semi = 1};
    PrepareDrawPatches(&plan, 0);
    assert(plan.patchesReady && plan.dense && s_vitaCommands[0].patchEnd == plan.count);
    assert(plan.densePatch.x == 8 && plan.densePatch.y == 280 &&
           plan.densePatch.w == 32 && plan.densePatch.h == 20);
    assert(s_drawEnv.clip.y == 16);
}
#endif

static void CheckMidpoint(void) {
    const RenderCtx ctx = {.clipW = 320, .clipH = 240};
    s_vitaCommands[0] = (VitaDrawCommand){.ctx = ctx, .tile = 1, .right = 322, .bottom = 242,
        .verts = {{0,0,0,0},{320,0,0,0},{0,240,0,0},{320,240,0,0}}};
    s_vitaCommands[1] = (VitaDrawCommand){.ctx = ctx, .textured = 1, .world = OT_WORLD,
        .key = 1u << 20, .category = PC_FPS_UNIT, .left = 39, .top = 19, .right = 54, .bottom = 34,
        .verts = {{40,20,0,0},{52,20,12,0},{40,32,0,12},{52,32,12,12}}};
    unsigned first = PC_FpsSaveCommands(0, 2, 1);
    for (int i = 0; i < 4; ++i) s_vitaCommands[1].verts[i].x += 8;
    assert(PC_FpsSaveCommands(1, 2, 1) != first);
    PC_FpsPrepareAsync(0, 1, 1, NULL, 0, 0, 0);
    assert(s_renderPrep.midpoint);
    VitaGpuResult result = VITA_GPU_STATE;
    unsigned motion = 0, work = 0;
    unsigned attempts;
    for (attempts = 0; attempts < 100; ++attempts) {
        if (PC_FpsReady(0, 1, 1, NULL, 0, 0, 0, &result, &motion, &work)) break;
        SDL_Delay(1);
    }
    assert(attempts < 100 && result == VITA_GPU_OK && motion == PC_FPS_UNIT);
    assert(s_fpsPrepared.count == 2 && s_fpsPrepared.packets[1].verts[0].x == 44);
    assert(s_fpsCommands[0].commands[1].verts[0].x == 40);
    assert(s_fpsCommands[1].commands[1].verts[0].x == 48);
    assert(s_vitaCommands[1].verts[0].x == 48);
    assert(PC_FpsReady(0, 0, 2, NULL, 0, 0, 0, &result, &motion, &work) && result == VITA_GPU_EMPTY);
    assert(PC_FpsReady(0, 1, 3, NULL, 0, 0, 1, &result, &motion, &work) &&
           result == VITA_GPU_FPS_BACKDROP);
    s_vitaCommands[1].category = PC_FPS_TERRAIN;
    s_vitaCommands[1].key = 0x80000021u;
    PC_FpsSaveCommands(0, 2, 1);
    for (int i = 0; i < 4; ++i) s_vitaCommands[1].verts[i].x += 12;
    PC_FpsSaveCommands(1, 2, 1);
    assert(PC_FpsReady(0, 1, 4, NULL, 0, 0, 0, &result, &motion, &work) &&
           result == VITA_GPU_OK && motion == PC_FPS_TERRAIN);
    assert(s_fpsPrepared.packets[1].verts[0].x == 54);
    s_vitaCommands[2] = s_vitaCommands[1];
    PC_FpsSaveCommands(1, 3, 1);
    assert(PC_FpsReady(0, 1, 5, NULL, 0, 0, 0, &result, &motion, &work) &&
           result == VITA_GPU_EMPTY);
}
#endif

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
#ifdef VH_VITA_RC1
    assert(SDL_setenv("VH_GXM_DENSE_EFFECT_PATCH", "1", 1) == 0);
#endif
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
#ifdef VH_VITA_60FPS
    CheckMidpoint();
#ifdef VH_VITA_RC1
    CheckDensePlan();
#endif
#endif
    VitaRenderShutdown();
    SDL_Quit();
    puts("Vita OT worker order, geometry bounds, draw mode, malformed input and shutdown PASS");
    return 0;
}
