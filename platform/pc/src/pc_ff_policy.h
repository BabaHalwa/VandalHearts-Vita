#ifndef VH_PC_FF_POLICY_H
#define VH_PC_FF_POLICY_H

typedef struct { int down, captured; } PcFfGesture;

/* Return 1 on a completed tap, or while a valid hold is down. */
static inline int PC_FfGestureStep(PcFfGesture *g, int touches, int inside, int allowed, int hold) {
    if (!touches) {
        int tap = allowed && !hold && g->down && g->captured;
        g->down = g->captured = 0;
        return tap;
    }
    if (!g->down) g->captured = allowed && touches == 1 && inside;
    if (!allowed || touches != 1 || !inside) g->captured = 0;
    g->down = 1;
    return hold && g->captured;
}

static inline int PC_FfPlayerAnimation(int state, int substate) {
    switch (state) {
    case 7: return substate == 2;                        /* committed movement */
    case 12: return substate == 2;                       /* attack after targeting */
    case 13: case 17: return substate == 4;              /* spell or item after targeting */
    default: return 0;
    }
}

static inline int PC_FfEnemyAllowed(int state, int substate, int full) {
    if (state < 0 || (state == 99 && substate == 1)) return 0;
    if (full) return 1;
    return (state >= 7 && state <= 12);                  /* movement, facing, attack, cast */
}

enum { PC_FF_HIT_X = 904, PC_FF_HIT_SIZE = 56, PC_FF_MENU_X = 780,
       PC_FF_MENU_Y = 10, PC_FF_OPTION_W = 52, PC_FF_OPTION_H = 32 };

/* A valid tap must both begin and remain in one region until release. */
static inline int PC_FfSelectorRegion(int open, int x, int y) {
    if (!open)
        return x >= PC_FF_HIT_X && x < 960 && y >= 0 && y < PC_FF_HIT_SIZE ? 4 : 0;
    if (x >= PC_FF_MENU_X && x < PC_FF_MENU_X + 3 * PC_FF_OPTION_W &&
        y >= PC_FF_MENU_Y && y < PC_FF_MENU_Y + PC_FF_OPTION_H)
        return 1 + (x - PC_FF_MENU_X) / PC_FF_OPTION_W;
    return 5;                                           /* outside dismisses */
}

static inline int PC_FfSelectorTap(PcFfGesture *g, int touches, int region) {
    if (!touches) {
        int tapped = g->captured;
        *g = (PcFfGesture){0};
        return tapped;
    }
    if (!g->down) g->captured = touches == 1 ? region : 0;
    else if (touches != 1 || region != g->captured) g->captured = 0;
    g->down = 1;
    return 0;
}

#endif
