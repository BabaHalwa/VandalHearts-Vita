/* pc_battle_speed.c -- battle-only fast-forward: the speed state, the battle-state gate, and the
 * pad-2 L2/R2 input edge. VSync() calls in for the pacing divisor and the leave-battle reset
 * (seams: pc_etc_internal.h). See docs/pc-port/subsystems/kernel.md, "Battle fast-forward". */
#include "PsyQ/libetc.h"
#include "state.h"
#include "pc_platform.h"
#include "pc_overlay.h"
#include "pc_etc_internal.h"
#ifdef VH_VITA_RC1
#include <SDL2/SDL.h>
#include <stdlib.h>
#include <string.h>
#include "audio.h"
#include "battle.h"
#include "field.h"
#include "object.h"
#include "window.h"
#include "pc_ff_policy.h"
#include "pc_vita_fps.h"
#include "pc_vita_log.h"
#ifdef __vita__
#include <psp2/touch.h>
#endif
#endif

/* ---- Battle-only fast-forward ---------------------------------------------------------------
 * A whole-tick speed multiplier, effective only in an active battle. See
 * docs/pc-port/subsystems/kernel.md, "Battle fast-forward". */
#ifndef VH_VITA_RC1
#define VH_BATTLE_SPEED_MAX 2
static int s_battleSpeed = 1;
#endif

int PC_InActiveBattle(void) {
    /* Matches core/main.c's State_Battle() dispatch set exactly. See
     * docs/pc-port/subsystems/kernel.md, "Battle fast-forward". */
    switch (gState.primary) {
    case STATE_3:
    case STATE_LOAD_IN_BATTLE_SAVE:
    case STATE_27:
    case STATE_30:
    case STATE_31:
        return 1;
    default:
        return 0;
    }
}

#ifndef VH_VITA_RC1
/* Effective speed for the OSD indicator: 1 when not in a battle so the readout hides. */
int PC_BattleSpeedGet(void) {
    return PC_InActiveBattle() ? s_battleSpeed : 1;
}

/* Edge-detect the pad-2 (high-word) L2/R2 bits and step the speed. Fed the full 32-bit pad word from
 * PadRead(). Only adjustable in an active battle with the options overlay closed. */
void PC_BattleSpeedInput(unsigned int pad) {
    static unsigned int prev = 0;
    unsigned int hi = pad >> 16;                     /* pad 2 lives in the high word */
    unsigned int newpress = hi & ~prev;              /* rising edges -> one step per tap */
    prev = hi;
    if (!PC_InActiveBattle() || PC_OverlayIsOpen()) return;
    if ((newpress & PADR2) && s_battleSpeed < VH_BATTLE_SPEED_MAX) s_battleSpeed++;
    if ((newpress & PADL2) && s_battleSpeed > 1)                   s_battleSpeed--;
}


int PC_BattleSpeedRaw(void) { return s_battleSpeed; }   /* diagnostics label (VH_FRAME_TIME) */

/* Fast-forward resets to 1x on leaving battle, so it never carries into the next battle or an
 * overworld save -- each battle starts at normal speed (called once per VSync). */
void PC_BattleSpeedReset(void) { if (!PC_InActiveBattle()) s_battleSpeed = 1; }

#else

static struct {
    PcFfGesture gesture;
    int rate, full, touch, selected, selector, composed, armed, effective, frame;
    unsigned lastPresented, lastTick, report, frames, fastTicks, fastMs, dropped;
    int lastRate;
    const char *reason;
} s_ff = {.rate = 2, .selected = 1, .effective = 1, .reason = "idle"};

static int ConfigIs(const char *key, const char *value) {
    const char *setting = getenv(key);
    return setting && !strcmp(setting, value);
}

void PC_BattleSpeedConfigure(void) {
    s_ff.rate = ConfigIs("VH_FF_SPEED", "3") ? 3 : 2;
    s_ff.full = !ConfigIs("VH_FF_SCOPE", "animations");
    s_ff.touch = !ConfigIs("VH_FF_TOUCH", "0");
    s_ff.selector = s_ff.gesture.captured = 0;
}

static int BattleVisible(void) {
    return PC_InActiveBattle() && gState.primary != STATE_27 && gState.secondary >= 3;
}

static int BattleContext(void) {
    return BattleVisible() && gState.secondary == 3 &&
           gState.vsyncMode == 2 && gState.battleEval == BATTLE_EVAL_NONE &&
           !gState.fieldRenderingDisabled && !gState.inEvent && !gOverheadMapState;
}

void PC_BattleSpeedTouchPoll(int blocked) {
    int touches = 0, region = 0;
    if (blocked || !BattleVisible() || !s_ff.touch) {
        s_ff.selector = 0;
        s_ff.gesture = (PcFfGesture){.down = 1};
        return;
    }
#ifdef __vita__
    static int sampling, usable;
    static SceTouchPanelInfo panel;
    if (!sampling && s_ff.touch) {
        sampling = 1;
        usable = sceTouchGetPanelInfo(SCE_TOUCH_PORT_FRONT, &panel) >= 0 &&
                 sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START) >= 0;
    }
    if (usable) {
        SceTouchData data;
        if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &data, 1) > 0) {
            touches = data.reportNum;
            int w = panel.maxAaX - panel.minAaX + 1, h = panel.maxAaY - panel.minAaY + 1;
            if (touches == 1 && w > 0 && h > 0) {
                int x = (data.report[0].x - panel.minAaX) * 960 / w;
                int y = (data.report[0].y - panel.minAaY) * 544 / h;
                region = PC_FfSelectorRegion(s_ff.selector, x, y);
            }
        } else {
            /* A failed read is not a release. Avoid toggling on a dropped sample. */
            s_ff.gesture.captured = 0;
            return;
        }
    }
#endif
    int tapped = PC_FfSelectorTap(&s_ff.gesture, touches, region);
    if (tapped == 4) s_ff.selector = 1;
    else if (tapped) {
        if (tapped <= 3) s_ff.selected = tapped;
        s_ff.selector = 0;
    }
}

int PC_BattleSpeedRaw(void) { return s_ff.selected; }
int PC_BattleSpeedGet(void) { return s_ff.effective; }

void PC_BattleSpeedInput(unsigned int pad) {
    static unsigned previous;
    unsigned hi = pad >> 16, newpress = hi & ~previous;
    previous = hi;
    if (!BattleVisible() || PC_OverlayIsOpen()) return;
    if (newpress & PADR2) s_ff.selected = s_ff.rate;
    if (newpress & PADL2) s_ff.selected = 1;
}

void PC_BattleSpeedReset(void) {
    if (!BattleContext() || PC_OverlayIsOpen()) s_ff.effective = 1;
}

static const char *BattleSpeedBlocked(void) {
    int playerMotion = 0, manager = -1, managerSubstate = 0;
    for (int i = 0; i < OBJ_DATA_CT; ++i) {
        const Object *obj = &gObjectArray[i];
        switch (obj->functionIndex) {
        case OBJF_MSGBOX_TEXT: case OBJF_MSGBOX_PORTRAIT: return "dialogue";
        case OBJF_BATTLE_INTRO: case OBJF_BATTLE_ENEMY_EVENT: case OBJF_BATTLE_PLAYER_EVENT:
            return "scene transition";
        case OBJF_WINDOW_TBD_004: case OBJF_WINDOW_TBD_005:
            if (obj->state < 99 && (u8)obj->d.objf004.windowId == (u8)gWindowActiveIdx &&
                obj->d.objf004.choiceCt > 0)
                return "choice window";
            break;
        case OBJF_BATTLE_ACTIONS:
            if (obj->state == 99 && obj->state2 == 1) return "item confirmation";
            playerMotion |= PC_FfPlayerAnimation(obj->state, obj->state2) ||
                            (s_ff.full && (obj->state == 99 || obj->state == 100));
            break;
        case OBJF_BATTLE_MGR:
            manager = obj->state;
            managerSubstate = obj->state2;
            break;
        }
    }
    if (gIsEnemyTurn) {
        if (!PC_FfEnemyAllowed(manager, managerSubstate, s_ff.full)) return "enemy scope or confirmation";
    } else if (!playerMotion || !gClearSavedPadState) return "player input";
    /* Enemy movement preloads XA even when the unit never plays the clip. */
    if ((gXaCurrentID && gXaDuration) || PC_BattleAudioBusy()) return "XA or disc timing";
    return NULL;
}

void PC_BattleSpeedArm(void) {
    s_ff.armed = 1;
    s_ff.frame = 0;
}

int PC_BattleSpeedTake(int waits) {
    int armed = s_ff.armed;
    s_ff.armed = 0;
    s_ff.frame = armed;
    s_ff.effective = 1;
    s_ff.reason = "idle";
    if (!armed || PC_BattleSpeedRaw() == 1) return 1;
    if (waits != 2 || !BattleContext() || PC_OverlayIsOpen()) {
        s_ff.reason = "normal cadence or scene transition";
        return 1;
    }
    const char *blocked = BattleSpeedBlocked();
    if (blocked) {
        s_ff.reason = blocked;
        return 1;
    }
    s_ff.reason = "active";
    return s_ff.effective = s_ff.selected;
}

int PC_BattleSpeedSkipPresent(void) {
    if (!s_ff.frame) return 0;
    unsigned now = SDL_GetTicks();
    /* At 3x the game can generate 90 original frames per second. Keep every
     * native draw and limit display copies to the next available 60 Hz slot. */
    int overlay = PC_BattleSpeedBadge() | (s_ff.selector << 2);
    if (s_ff.effective > 2 && s_ff.lastPresented && now - s_ff.lastPresented < 15 &&
        overlay == s_ff.composed) {
        s_ff.dropped++;
        return 1;
    }
    s_ff.lastPresented = now;
    return 0;
}

int PC_BattleSpeedBadge(void) {
    return PC_OverlayIsOpen() || !BattleVisible() || !s_ff.touch ? 0 : s_ff.selected;
}

int PC_BattleSpeedSelectorOpen(void) { return s_ff.selector; }

void PC_BattleSpeedComposed(void) {
    s_ff.composed = PC_BattleSpeedBadge() | (s_ff.selector << 2);
}

void PC_BattleSpeedEndFrame(void) {
    s_ff.frame = 0;
    if (!g_pcFpsDiag) return;
    unsigned now = SDL_GetTicks();
    int requested = PC_BattleSpeedRaw();
    if (s_ff.effective > 1 && s_ff.lastRate == s_ff.effective) {
        s_ff.fastTicks++;
        s_ff.fastMs += now - s_ff.lastTick;
    }
    s_ff.lastTick = now;
    s_ff.lastRate = s_ff.effective;
    if (!s_ff.report && requested > 1) s_ff.report = now;
    if (!s_ff.report) return;
    s_ff.frames++;
    if (now - s_ff.report < 2000) return;
    double hz = s_ff.fastMs ? 1000.0 * s_ff.fastTicks / s_ff.fastMs : 0.0;
    PC_LOG("[fps-fast-forward] requested=%dx effective=%dx simHz=%.2f acceleratedHz=%.2f achieved=%.2fx "
           "skippedPresent=%u reason=%s\n", requested, s_ff.effective,
           1000.0 * s_ff.frames / (now - s_ff.report), hz, hz / 29.97, s_ff.dropped, s_ff.reason);
    s_ff.frames = s_ff.fastTicks = s_ff.fastMs = s_ff.dropped = 0;
    s_ff.report = requested > 1 ? now : 0;
}
#endif
