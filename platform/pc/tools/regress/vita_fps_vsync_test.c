/* Exercise the production VSync with a deterministic fake device clock and
 * optional rendering work in the idle interval. Compare stdout across modes. */
#include <SDL2/SDL.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "pc_vita_fps.h"
#include "pc_fps_geometry.h"
#include "pc_profile.h"

int VSync(int mode);
int g_pcTargetFps, g_pcFpsDiag;
int g_pcAudioBypass;
int g_pcProfile;
static Uint32 ticks;
static unsigned xa, seq, pump, extra, spu;
static int speed = 1;

Uint32 SDL_GetTicks(void) { return ticks; }
void PC_DiagIdleDelay(unsigned ms) { ticks += ms; }
void PC_FpsNoteLimiter(unsigned elapsedMs) { (void)elapsedMs; }
void PC_LangBoot(void) {}
void PC_BalanceBoot(void) {}
void PC_DiagFrameEntry(int mode) { (void)mode; }
PcProfileTime PC_ProfileNow(void) { return ticks; }
void PC_ProfileAdd(PcProfilePhase phase, PcProfileTime start) { (void)phase; (void)start; }
void PC_GpuPumpEvents(void) { pump++; }
void PC_BattleSpeedReset(void) {}
int PC_BattleSpeedGet(void) { return speed; }
int PC_InActiveBattle(void) { return 1; }
void PC_DiagVSyncRows(void) {}
void PC_CdXaUpdate(void) { xa++; }
void PC_SeqTick(void) { seq++; }
void PC_SpuAsyncPoll(void) { spu++; }
void PC_GpuTraceArmBattle(int on) { assert(on); }
void PC_SmokeFrame(void) {}
void PC_DiagFps(int mode) { (void)mode; }

void PC_FpsWaitForOriginalTick(double deadline, double vblankMs, int eligible) {
    if (eligible && PC_FpsHasBudget(ticks, deadline - vblankMs, deadline, 4)) {
        ticks = (Uint32)(deadline - vblankMs) + 4;
        extra++;
    }
}

int main(int argc, char **argv) {
    assert(argc == 2);
    g_pcTargetFps = atoi(argv[1]);
    unsigned expected = 0;
    assert(VSync(-1) == 0);
    for (int i = 0; i < 480; i++) {
        int mode = i % 9 < 7 ? 2 : i % 2;
        speed = i >= 220 && i < 240 ? 2 : 1;
        ticks += i % 53 == 7 ? 67 : i % 9;
        expected += mode == 2 ? 2 : 1;
        assert(VSync(mode) == (int)expected);
        assert(VSync(-1) == (int)expected);
        assert(xa == seq && seq == pump && pump == (unsigned)i + 1);
        assert(spu == 2 * pump);
        printf("%d ticks=%u vblank=%u seq=%u xa=%u spu=%u\n", i, ticks, expected, seq, xa, spu);
    }
    assert(g_pcTargetFps == 60 ? extra > 200 : extra == 0);
    fprintf(stderr, "mode=%d optional=%u\n", g_pcTargetFps, extra);
    return 0;
}
