#include "pc_release_settings.h"
#ifdef VH_VITA_RC1
#include "pc_etc_internal.h"
#endif
#ifdef __vita__
#include <psp2/power.h>
#include "pc_vita_log.h"
#endif
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BOOL(g,k,l,h,d,r)   {k,l,h,"0|1",g,d,1,r}
#define PICK(g,k,l,h,c,d,m,r) {k,l,h,c,g,d,m,r}

enum { POWER_SYSTEM, POWER_BATTERY, POWER_PERFORMANCE, POWER_MAXIMUM };

const PcReleaseSetting pcReleaseSettings[] = {
#ifdef VH_VITA_60FPS
    PICK(VH_GRAPHICS,"VH_FPS_MODE","Frame rate preset","Quality uses HD and original cadence. Performance uses native resolution and adaptive 60 FPS. Restart to apply.","manual|quality|performance|hd60|adaptive",2,4,1),
    PICK(VH_GRAPHICS,"VH_TARGET_FPS","Frame rate","60 renders distinct midpoints when there is time. 30 uses the original presentation cadence.","30|60",1,1,1),
#endif
    PICK(VH_GRAPHICS,"VH_ASPECT","Aspect ratio","Widescreen adds world geometry. FMVs keep their original aspect.","4:3|16:9",1,1,1),
#ifdef VH_VITA_60FPS
    PICK(VH_GRAPHICS,"VH_GXM_SCALE","Render resolution","Native saves GPU time. HD uses a 640x480 central image.","1|2",0,1,1),
#else
    PICK(VH_GRAPHICS,"VH_GXM_SCALE","Render resolution","Native saves GPU time. HD uses a 640x480 central image.","1|2",1,1,1),
#endif
    BOOL(VH_GRAPHICS,"VH_VITA_GPU","Hardware renderer","GXM uses Vita hardware. Off selects the software renderer.",1,1),
    BOOL(VH_GRAPHICS,"VH_WIDE_EFFECTS","Widescreen effects","Extends compatible fades and PS1 blends into the wings.",1,1),
    BOOL(VH_GRAPHICS,"VH_PANORAMA_FIX","Panorama correction","Corrects sampling at scrolling background tile edges.",1,1),
    BOOL(VH_GRAPHICS,"VH_PORTRAIT_EXACT","Exact portraits","Uses original texel coverage for speaking portrait layers.",1,1),
    PICK(VH_PERFORMANCE,"VH_POWER_PROFILE","Power profile","Performance uses native 444 MHz. Maximum needs plugin support. System leaves clocks alone.","system|battery|performance|maximum",POWER_PERFORMANCE,POWER_MAXIMUM,0),
    BOOL(VH_PERFORMANCE,"VH_GXM_DENSE_EFFECT_PATCH","Dense effects","Uses ordered native patches for crowded translucent effects.",1,1),
    PICK(VH_PERFORMANCE,"VH_THREADS","CPU threading","Fourth core requires CAPUnlocker. It falls back to standard.","1|3|4",2,2,1),
    PICK(VH_PERFORMANCE,"VH_SPU_REFILL","SPU refill work","Sync uses the game thread. Batch offloads complete refills.","tail|batch|sync",1,2,1),
    BOOL(VH_PERFORMANCE,"VH_RENDER_WORKER","Render worker","Prepares ordering-table commands on a worker.",1,1),
#ifdef VH_VITA_RC1
    PICK(VH_CONTROLS,"VH_FF_SPEED","Battle speed","Default speed for the controller shortcut. Select 2x or 3x directly on the touchscreen.","2|3",0,1,0),
    PICK(VH_CONTROLS,"VH_FF_SCOPE","Fast-forward scope","Animations includes committed movement and effects. Full also includes the enemy turn.","animations|full",1,1,0),
    BOOL(VH_CONTROLS,"VH_FF_TOUCH","Fast-forward touch control","Shows and enables the front touchscreen button in battle.",1,0),
#endif
    BOOL(VH_PERFORMANCE,"VH_GXM_HIRES_OPAQUE","HD opaque optimization","Skips redundant HD seed copies when safe.",1,1),
    BOOL(VH_PERFORMANCE,"VH_XA_PREFETCH","XA read-ahead","Experimental audio sector prefetch on multicore.",0,1),
    BOOL(VH_MOVIES,"VH_VITA_H264","Movie decoder","H.264 uses optional MP4s. Missing or invalid movies use MDEC.",1,0),
    PICK(VH_ADVANCED,"VH_GXM_SCHEDULE","GXM scheduling","C retains compatible targets. A is the comparison mode.","A|C",1,1,0),
    {"VH_ATLAS_ENTRY_LIMIT","Atlas entries","Texture metadata limit. Use 1024 for normal play.",NULL,VH_ADVANCED,1024,1024,1},
    PICK(VH_ADVANCED,"VH_WIDE_POLICY","Widescreen policy","Force bypasses scene policy and keeps renderer safety checks.","auto|force",0,1,1),
    PICK(VH_ADVANCED,"VH_WIDE_LAYOUT","Widescreen layout","Packed stores only the wings. Full is a comparison layout.","packed|full",0,1,1),
#ifdef VH_VITA_60FPS
    PICK(VH_ADVANCED,"VH_WIDE_SCALE","Widescreen resolution","Match the center resolution when testing 60 FPS.","1|2",0,1,1),
    BOOL(VH_DIAGNOSTICS,"VH_FPS_DIAG","Interpolation log","Records motion coverage, deadlines, work and display queue cadence.",0,1),
#else
    PICK(VH_ADVANCED,"VH_WIDE_SCALE","Widescreen resolution","HD wings require HD GXM. Native wings use 426x240 output.","1|2",1,1,1),
#endif
    PICK(VH_ADVANCED,"VH_INTERNAL_SCALE","Software surface scale","Fixed at 1 on Vita. Change GXM scale under Graphics.","1",0,0,1),
    BOOL(VH_ADVANCED,"VH_VITA_GPU_BLEND","GXM blending","Enables PS1 transparency on the hardware renderer.",1,1),
    BOOL(VH_ADVANCED,"VH_GXM_EFFECT_PATCHES","Local effects patches","Groups small CPU effects while preserving draw order.",1,1),
    BOOL(VH_ADVANCED,"VH_ACCURATE","Accurate software GPU","PS1 texture, dithering and blending rules in software.",1,1),
    BOOL(VH_ADVANCED,"VH_RCNT1_NORMALIZE","Timer compatibility","Developer workaround for very slow builds.",0,1),
    BOOL(VH_ADVANCED,"VH_HDPACK","External HD assets","Allows a compatible user-installed HD pack.",0,1),
    BOOL(VH_ADVANCED,"VH_FAST_BOOT","Faster startup","Shortens simulated disc delays before the first movie.",1,1),
    BOOL(VH_DIAGNOSTICS,"VH_FPS_DISPLAY","FPS display","Shows display presents per second, including repeated frames.",0,0),
    BOOL(VH_DIAGNOSTICS,"VH_WIDE_OSD","Widescreen overlay","Shows active aspect and fallback reasons.",0,0),
    BOOL(VH_DIAGNOSTICS,"VH_MULTICORE_OSD","Multicore overlay","Displays worker statistics with frame profiling enabled.",0,0),
    PICK(VH_DIAGNOSTICS,"VH_PROFILE","Frame profiling","Enable verbose logging to save detailed timing to disk.","0|1|2",0,2,0),
    BOOL(VH_DIAGNOSTICS,"VH_VERBOSE","Verbose log","Enables detailed renderer, movie and profile messages.",0,0),
    BOOL(VH_DIAGNOSTICS,"VH_FPS_LOG","FPS log","Developer per-second simulation cadence logging.",0,1),
    BOOL(VH_DIAGNOSTICS,"VH_AUDIO_BYPASS","Audio bypass","Developer setting. Disables gameplay audio for benchmarks.",0,1),
    BOOL(VH_DIAGNOSTICS,"VH_SEQ_MUTE","Mute sequenced music","Developer setting. Mutes game music and keeps effects.",0,1),
    BOOL(VH_CONTROLS,"VH_CAM_INVERT_X","Invert camera X","Reverses right-stick horizontal camera control.",0,0),
    BOOL(VH_CONTROLS,"VH_CAM_INVERT_Y","Invert camera Y","Reverses right-stick vertical camera control.",1,0),
    PICK(VH_CONTROLS,"VH_BUTTON_LABELS","Button labels","Selects the button legend style for port screens.","0|1",0,1,0),
};

#define COUNT (sizeof(pcReleaseSettings) / sizeof(pcReleaseSettings[0]))
static int running[COUNT], chosen[COUNT];
int g_vhReleaseVerbose, g_vhReleaseFPS, g_vhReleaseWideOsd, g_vhReleaseMulticoreOsd;
extern int g_pcProfileSetting, g_camInvertX, g_camInvertY, g_btnLabels, g_vitaGpuSchedule;

enum { CLOCK_CPU, CLOCK_GPU, CLOCK_BUS, CLOCK_XBAR, CLOCK_COUNT };
static int clocks[CLOCK_COUNT], maximumFallback, powerSetFailed;

void PC_ReleasePowerRead(void) {
#ifdef __vita__
    clocks[CLOCK_CPU] = scePowerGetArmClockFrequency();
    clocks[CLOCK_GPU] = scePowerGetGpuClockFrequency();
    clocks[CLOCK_BUS] = scePowerGetBusClockFrequency();
    clocks[CLOCK_XBAR] = scePowerGetGpuXbarClockFrequency();
#endif
}

const char *PC_ReleasePowerLine(void) {
    static char line[64];
    char values[CLOCK_COUNT][4];
    for (int i = 0; i < CLOCK_COUNT; ++i) {
        unsigned mhz = clocks[i];
        if (mhz && mhz <= 999) snprintf(values[i], sizeof(values[i]), "%u", mhz);
        else strcpy(values[i], "?");
    }
    snprintf(line, sizeof(line), "MHz CPU %s GPU %s BUS %s XBAR %s%s",
             values[CLOCK_CPU], values[CLOCK_GPU], values[CLOCK_BUS], values[CLOCK_XBAR],
             powerSetFailed ? " (set failed)" : maximumFallback ? " (500 fallback)" : "");
    return line;
}

static void ApplyPower(int profile) {
#ifdef __vita__
    static const int targets[][CLOCK_COUNT] = {
        {0, 0, 0, 0}, {333, 111, 222, 111}, {444, 222, 222, 166}, {500, 222, 222, 166},
    };
    const int *target = targets[profile];
    maximumFallback = powerSetFailed = 0;
    if (profile != POWER_SYSTEM) {
        /* Set dependent clocks after the bus, and read all four after the last setter. */
        int cpu = scePowerSetArmClockFrequency(target[CLOCK_CPU]);
        int bus = scePowerSetBusClockFrequency(target[CLOCK_BUS]);
        int gpu = scePowerSetGpuClockFrequency(target[CLOCK_GPU]);
        int xbar = scePowerSetGpuXbarClockFrequency(target[CLOCK_XBAR]);
        PC_ReleasePowerRead();
        if (profile == POWER_MAXIMUM && (cpu < 0 || clocks[CLOCK_CPU] != target[CLOCK_CPU])) {
            PC_LOG("[power] 500 MHz unconfirmed (set=%#x read=%d); requesting 444 MHz\n",
                   (unsigned)cpu, clocks[CLOCK_CPU]);
            maximumFallback = 1;
            cpu = scePowerSetArmClockFrequency(targets[POWER_PERFORMANCE][CLOCK_CPU]);
            PC_ReleasePowerRead();
        }
        powerSetFailed = cpu < 0 || bus < 0 || gpu < 0 || xbar < 0;
        PC_LOG("[power] request CPU/GPU/BUS/XBAR=%d/%d/%d/%d set=%#x/%#x/%#x/%#x %s\n",
               maximumFallback ? 444 : target[CLOCK_CPU], target[CLOCK_GPU], target[CLOCK_BUS],
               target[CLOCK_XBAR], (unsigned)cpu, (unsigned)gpu, (unsigned)bus, (unsigned)xbar,
               PC_ReleasePowerLine());
    } else {
        PC_ReleasePowerRead();
        PC_LOG("[power] system-managed %s\n", PC_ReleasePowerLine());
    }
#else
    (void)profile;
#endif
}

int PC_ReleaseSettingCount(void) { return COUNT; }

const char *PC_ReleaseSettingText(int row, int value) {
    static char text[16];
    const char *choice = pcReleaseSettings[row].choices;
    if (!choice) {
        snprintf(text, sizeof(text), "%d", value);
        return text;
    }
    while (value-- > 0) choice = strchr(choice, '|') + 1;
    size_t n = strcspn(choice, "|");
    memcpy(text, choice, n);
    text[n] = '\0';
    return text;
}

static int FindSetting(const char *key) {
    for (int i = 0; i < (int)COUNT; ++i)
        if (!strcmp(key, pcReleaseSettings[i].key)) return i;
    return -1;
}

static int ReadSetting(int row, const char *value) {
    if (!value || !*value) return -1;
    const PcReleaseSetting *setting = &pcReleaseSettings[row];
    if (!strcmp(setting->key, "VH_GXM_SCHEDULE")) {
        if (!strcmp(value, "0")) return 0;
        if (!strcmp(value, "1")) return 1;
    }
    if (setting->choices) {
        for (int i = 0; i <= setting->maximum; ++i)
            if (!strcmp(value, PC_ReleaseSettingText(row, i))) return i;
        return -1;
    }
    char *end;
    errno = 0;
    long number = strtol(value, &end, 10);
    return !errno && !*end && number >= 1 && number <= setting->maximum ? (int)number : -1;
}

int PC_ReleaseSettingParse(const char *key, const char *value) {
    int row = FindSetting(key);
    return row < 0 || ReadSetting(row, value) >= 0;
}

static void Apply(int row, int value) {
    const char *key = pcReleaseSettings[row].key;
    setenv(key, PC_ReleaseSettingText(row, value), 1);
    if (!strcmp(key, "VH_POWER_PROFILE")) ApplyPower(value);
    if (!strcmp(key, "VH_VERBOSE")) g_vhReleaseVerbose = value;
    if (!strcmp(key, "VH_FPS_DISPLAY")) g_vhReleaseFPS = value;
    if (!strcmp(key, "VH_WIDE_OSD")) g_vhReleaseWideOsd = value;
    if (!strcmp(key, "VH_MULTICORE_OSD")) g_vhReleaseMulticoreOsd = value;
    if (!strcmp(key, "VH_GXM_SCHEDULE")) g_vitaGpuSchedule = value;
    if (!strcmp(key, "VH_PROFILE")) g_pcProfileSetting = value;
    if (!strcmp(key, "VH_CAM_INVERT_X")) g_camInvertX = value;
    if (!strcmp(key, "VH_CAM_INVERT_Y")) g_camInvertY = value;
    if (!strcmp(key, "VH_BUTTON_LABELS")) g_btnLabels = value;
#ifdef VH_VITA_RC1
    if (!strncmp(key, "VH_FF_", 6)) PC_BattleSpeedConfigure();
#endif
}

void PC_ReleaseSettingBoot(void) {
    for (int i = 0; i < (int)COUNT; ++i) {
        const PcReleaseSetting *setting = &pcReleaseSettings[i];
        int value = ReadSetting(i, getenv(setting->key));
        running[i] = chosen[i] = value < 0 ? setting->defaults : value;
        Apply(i, chosen[i]);
    }
#ifdef VH_VITA_60FPS
    const char *mode = getenv("VH_FPS_MODE");
    if (mode && strcmp(mode, "manual")) {
        int hd = !strcmp(mode, "quality") || !strcmp(mode, "hd60");
        setenv("VH_TARGET_FPS", !strcmp(mode, "quality") ? "30" : "60", 1);
        setenv("VH_GXM_SCALE", hd ? "2" : "1", 1);
        setenv("VH_WIDE_SCALE", hd ? "2" : "1", 1);
    }
#endif
}

int PC_ReleaseSettingValue(int row) { return chosen[row]; }
int PC_ReleaseSettingPending(int row) { return chosen[row] != running[row]; }

int PC_ReleaseSettingVisible(int row) {
#ifdef VH_VITA_RC1
    const char *key = pcReleaseSettings[row].key;
    return strcmp(key, "VH_TARGET_FPS") && strcmp(key, "VH_GXM_SCALE") && strcmp(key, "VH_WIDE_SCALE");
#else
    (void)row;
    return 1;
#endif
}

int PC_ReleaseSettingStep(int row, int value, int direction) {
    const PcReleaseSetting *s = &pcReleaseSettings[row];
#ifdef VH_VITA_RC1
    if (!strcmp(s->key, "VH_FPS_MODE"))
        return value == 1 ? 2 : value == 2 || value == 4 ? 1 : direction > 0 ? 2 : 1;
#endif
    if (s->choices) {
        int next = value + direction;
        return next < 0 ? s->maximum : next > s->maximum ? 0 : next;
    }
    int next = value + direction * 16;
    return next < 1 ? 1 : next > s->maximum ? s->maximum : next;
}

int PC_ReleaseSettingWrite(int row, int value) {
    const PcReleaseSetting *setting = &pcReleaseSettings[row];
    if (value < (setting->choices ? 0 : 1) || value > setting->maximum) return 0;
    const char *key = setting->key, *text = PC_ReleaseSettingText(row, value);
    if (!PC_ReleaseSaveBatch(&key, &text, 1)) return 0;
    chosen[row] = value;
    if (!setting->restart && running[row] != value) {
        Apply(row, value);
        running[row] = value;
    }
    return 1;
}

int PC_ReleaseSettingsReset(void) {
    const char *keys[COUNT], *values[COUNT];
    char storage[COUNT][16];
    for (int i = 0; i < (int)COUNT; ++i) {
        keys[i] = pcReleaseSettings[i].key;
        snprintf(storage[i], sizeof(storage[i]), "%s", PC_ReleaseSettingText(i, pcReleaseSettings[i].defaults));
        values[i] = storage[i];
    }
    if (!PC_ReleaseSaveBatch(keys, values, COUNT)) return 0;
    for (int i = 0; i < (int)COUNT; ++i) {
        chosen[i] = pcReleaseSettings[i].defaults;
        if (!pcReleaseSettings[i].restart && running[i] != chosen[i]) {
            Apply(i, chosen[i]);
            running[i] = chosen[i];
        }
    }
    return 1;
}
