#include <SDL2/SDL.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "state.h"
#include "object.h"
#include "pc_etc_internal.h"
#include "pc_ff_policy.h"
#include "pc_profile.h"
#include "pc_release_settings.h"
#include "pc_vita_fps.h"
#ifdef VH_VITA_RC2
#include "pc_credit_timing.h"
s32 gXaDuration;
#endif

State gState;
Object gObjectArray[OBJ_DATA_CT];
s32 gClearSavedPadState;
s16 gWindowActiveIdx;
u8 gIsEnemyTurn, gOverheadMapState, gXaCurrentID, gXaIdToPrepare;
int g_pcTargetFps = 60, g_pcFpsDiag, g_pcProfile, g_pcAudioBypass;
int g_pcProfileSetting, g_vitaGpuSchedule;
static Uint32 ticks;
static Uint8 keys[SDL_NUM_SCANCODES];
static int overlay, busy;
static unsigned xa, seq, spu, menu, input, audioTransitions, historyResets;
static char saved[16];

Uint32 SDL_GetTicks(void) { return ticks; }
Uint64 SDL_GetPerformanceCounter(void) { return ticks * 1000ull; }
Uint64 SDL_GetPerformanceFrequency(void) { return 1000000; }
void SDL_Delay(Uint32 ms) { ticks += ms; }
const Uint8 *SDL_GetKeyboardState(int *count) { if (count) *count = sizeof(keys); return keys; }
void SDL_PumpEvents(void) {}
int PC_OverlayIsOpen(void) { return overlay; }
void PC_OverlayToggle(void) { overlay = !overlay; }
void PC_OverlayInput(int button) { (void)button; input++; }
int PC_ReleaseDrawMenu(void) { menu++; return 1; }
void PC_ReleaseMenuEnd(void) {}
void PC_SpuMenuPause(int pause) { assert(pause == (audioTransitions < 2)); audioTransitions++; }
void PC_XaMenuPause(int pause) { assert(pause == (audioTransitions < 2)); audioTransitions++; }
int PC_BattleAudioBusy(void) { return busy; }
int PC_ReleaseSaveBatch(const char *const *k, const char *const *v, int count) {
    assert(count == 1 && !strcmp(k[0], "VH_FPS_MODE"));
    snprintf(saved, sizeof(saved), "%s", v[0]);
    return 1;
}
void PC_DiagIdleDelay(unsigned ms) { ticks += ms; }
void PC_FpsNoteLimiter(unsigned ms) { (void)ms; }
void PC_FpsResetPresentation(void) { historyResets++; }
void PC_LangBoot(void) {}
void PC_BalanceBoot(void) {}
void PC_DiagFrameEntry(int mode) { (void)mode; }
PcProfileTime PC_ProfileNow(void) { return ticks; }
void PC_ProfileAdd(PcProfilePhase phase, PcProfileTime start) { (void)phase; (void)start; }
void PC_GpuPumpEvents(void) {}
void PC_DiagVSyncRows(void) {}
void PC_CdXaUpdate(void) { xa++; }
void PC_SeqTick(void) { seq++; }
void PC_SpuAsyncPoll(void) { spu++; }
void PC_GpuTraceArmBattle(int on) { (void)on; }
void PC_SmokeFrame(void) {}
unsigned PC_SmokePadHold(void) { return 0; }
void PC_DiagFps(int mode) { (void)mode; }
void PC_FpsWaitForOriginalTick(double deadline, double vblank, int eligible) {
    (void)deadline; (void)vblank;
    assert(!eligible || PC_BattleSpeedGet() == 1);
}

static void TestGesture(void) {
    PcFfGesture g = {0};
    assert(!PC_FfGestureStep(&g, 1, 0, 1, 0));
    assert(!PC_FfGestureStep(&g, 1, 1, 1, 0));
    assert(!PC_FfGestureStep(&g, 0, 0, 1, 0));
#ifdef VH_VITA_RC2
    assert(PC_FfSelectorRegion(0, 903, 22) == 0);
    assert(PC_FfSelectorRegion(0, 904, 55) == 4);
    assert(PC_FfSelectorRegion(0, 904, 56) == 0);
    assert(PC_FfSelectorRegion(1, 781, 20) == 1);
    assert(PC_FfSelectorRegion(1, 847, 20) == 2);
    assert(PC_FfSelectorRegion(1, 919, 20) == 3);
    assert(PC_FfSelectorRegion(1, 600, 200) == 5);
    assert(!PC_FfSelectorTap(&g, 1, 4));
    assert(PC_FfSelectorTap(&g, 0, 0) == 4);
    assert(!PC_FfSelectorTap(&g, 1, 3));
    assert(!PC_FfSelectorTap(&g, 2, 3));
    assert(!PC_FfSelectorTap(&g, 0, 0));
    assert(!PC_FfSelectorTap(&g, 1, 2));
    assert(PC_FfSelectorTap(&g, 0, 0) == 2);
    assert(PC_CreditLight(0, 6.242) == 0 && PC_CreditLight(1, 6.242) == 255);
    assert(PC_CreditLight(3, 6.242) == 255 && PC_CreditLight(5.742, 6.242) == 128);
    assert(PC_CreditLight(6.242, 6.242) == 0 && PC_CreditLight(2, 2) == 0);
#endif
    assert(!PC_FfGestureStep(&g, 1, 1, 1, 0));
    assert(PC_FfGestureStep(&g, 0, 0, 1, 0));
    assert(!PC_FfGestureStep(&g, 0, 0, 1, 0));
    assert(PC_FfGestureStep(&g, 1, 1, 1, 1));
    assert(!PC_FfGestureStep(&g, 2, 1, 1, 1));
    assert(!PC_FfGestureStep(&g, 1, 1, 1, 1));
    assert(!PC_FfGestureStep(&g, 0, 0, 1, 1));
    assert(!PC_FfGestureStep(&g, 1, 1, 0, 0));
    assert(!PC_FfGestureStep(&g, 0, 0, 1, 0));
}

static void TestPreset(void) {
    int preset = -1, hidden = 0;
    for (int i = 0; i < PC_ReleaseSettingCount(); ++i) {
        if (!strcmp(pcReleaseSettings[i].key, "VH_FPS_MODE")) preset = i;
        if (!PC_ReleaseSettingVisible(i)) hidden++;
    }
    assert(preset >= 0 && hidden == 3);
    setenv("VH_FPS_MODE", "performance", 1);
    PC_ReleaseSettingBoot();
    assert(!strcmp(getenv("VH_GXM_SCALE"), "1") && !strcmp(getenv("VH_TARGET_FPS"), "60"));
    assert(PC_ReleaseSettingStep(preset, 2, 1) == 1);
    assert(PC_ReleaseSettingWrite(preset, 1) && PC_ReleaseSettingPending(preset));
    assert(!strcmp(saved, "quality") && !strcmp(getenv("VH_GXM_SCALE"), "1"));
    setenv("VH_FPS_MODE", saved, 1);
    PC_ReleaseSettingBoot();
    assert(!strcmp(getenv("VH_GXM_SCALE"), "2") && !strcmp(getenv("VH_TARGET_FPS"), "30"));
    setenv("VH_FPS_MODE", "hd60", 1);
    PC_ReleaseSettingBoot();
    assert(!strcmp(getenv("VH_GXM_SCALE"), "2") && !strcmp(getenv("VH_TARGET_FPS"), "60"));
}

static void TestPause(void) {
    int vblank = VSync(-1);
    keys[SDL_SCANCODE_SPACE] = keys[SDL_SCANCODE_RETURN] = 1;
    PadRead(0);
    assert(!overlay);
    Uint32 start = ticks;
    assert(PC_ReleaseOptionsTick(0) && overlay);
    keys[SDL_SCANCODE_SPACE] = keys[SDL_SCANCODE_RETURN] = 0;
    keys[SDL_SCANCODE_DOWN] = 1;
    for (int i = 0; i < 60; ++i) assert(PC_ReleaseOptionsTick(0));
    assert(menu == 61 && input > 1 && ticks - start >= 1000 && ticks - start <= 1020);
    keys[SDL_SCANCODE_DOWN] = 0;
    keys[SDL_SCANCODE_SPACE] = keys[SDL_SCANCODE_RETURN] = 1;
    assert(PC_ReleaseOptionsTick(0) && !overlay);
    assert(audioTransitions == 4 && historyResets == 2 && VSync(-1) == vblank);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    TestGesture();
    TestPreset();
    TestPause();
    int requested = atoi(argv[1]);
    setenv("VH_FF_SPEED", requested == 3 ? "3" : "2", 1);
    setenv("VH_FF_SCOPE", "full", 1);
    PC_BattleSpeedConfigure();
    gState.primary = STATE_30;
    gState.secondary = 3;
    gState.vsyncMode = 2;
    gClearSavedPadState = 1;
    gObjectArray[0].functionIndex = OBJF_BATTLE_ACTIONS;
    gObjectArray[0].state = 7;
    if (requested > 1) PC_BattleSpeedInput((unsigned)PADR2 << 16);
    Uint32 start = ticks;
#ifdef VH_VITA_RC2
    unsigned skipped = 0;
#endif
    for (int i = 0; i < 180; ++i) {
        int expected = requested, selection = i >= 40 && i < 50, dialogue = i >= 60 && i < 70;
        gObjectArray[0].state2 = selection ? 1 : 2;
        gObjectArray[1].functionIndex = dialogue ? OBJF_MSGBOX_TEXT : 0;
        busy = i >= 80 && i < 90;
        if (selection || dialogue || busy) expected = 1;
#ifdef VH_VITA_RC2
        gState.inEvent = i >= 95 && i < 100;
        if (gState.inEvent) expected = 1;
        gXaCurrentID = i >= 125 && i < 130 ? 136 : 0;
        gXaDuration = gXaCurrentID ? 100 : 0;
        if (gXaCurrentID) expected = 1;
#endif
        if (i >= 110) {
            gObjectArray[0].functionIndex = OBJF_BATTLE_MGR;
            gIsEnemyTurn = 1;
            gObjectArray[0].state = i >= 140 ? 99 : 5;
            gObjectArray[0].state2 = 1;
            if (i >= 140) expected = 1;
#ifdef VH_VITA_RC2
            gXaIdToPrepare = 137;                        /* preloaded, never played */
#endif
        }
        PC_BattleSpeedArm();
        assert(VSync(2) == (i + 1) * 2 && PC_BattleSpeedGet() == expected);
#ifdef VH_VITA_RC2
        assert(PC_BattleSpeedRaw() == requested && PC_BattleSpeedBadge() == requested);
#endif
        int skip = PC_BattleSpeedSkipPresent();
        assert(!skip || expected == 3);
#ifdef VH_VITA_RC2
        if (skip) skipped++;
        else PC_BattleSpeedComposed();
#endif
        PC_BattleSpeedEndFrame();
        assert(xa == (unsigned)i + 1 && xa == seq && spu == 2 * seq);
        printf("%d vblank=%d seq=%u xa=%u\n", i, VSync(-1), seq, xa);
    }
#ifdef VH_VITA_RC2
    assert(requested == 3 ? skipped > 0 : skipped == 0);
#endif
    assert(VSync(0) == 361 && PC_BattleSpeedGet() == 1);
    Uint32 elapsed = ticks - start;
    assert(requested == 1 ? elapsed > 5900 : requested == 2 ? elapsed < 5000 : elapsed < 4400);
    fprintf(stderr, "RC1 request=%dx elapsed=%u ms\n", requested, elapsed);
    return 0;
}
