#define _GNU_SOURCE 1   /* dladdr (PC_DiagSpellFxLog's symbol resolution) */
/* pc_diag.c -- the port's env-gated diagnostics: every VH_*-gated logger and meter for
 * inspecting live game state. Nothing runs unless its env var is set; per-tick CSV rows are
 * driven from VSync() via PC_DiagVSyncRows() (VSync(-1) is the frame column throughout). */
#include "pc_vita_log.h"
#include <SDL2/SDL.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include "PsyQ/libetc.h"
#include "state.h"
#include "object.h"
#include "graphics.h"
#include "field.h"
#include "pc_platform.h"
#include "pc_etc_internal.h"
#include "pc_profile.h"
#include "pc_spu_async.h"
#ifdef VH_MULTICORE_V2
#include "pc_vita_gpu.h"
#endif
#ifdef VH_XA_PREFETCH_WORKER
#include "pc_xa_prefetch.h"
#endif

#ifdef VH_FRAME_PROFILE
#ifdef __vita__
#include <psp2/kernel/processmgr.h>
#include <psp2/power.h>
#include "pc_gpu_internal.h"
void PC_VitaGpuTickBegin(void);
void PC_VitaGpuTickReport(void);
void PC_SlowPacketsReset(void);
void PC_SlowPacketsReport(void);
#endif
#include <string.h>

int g_pcProfile;
int g_pcProfileSetting;
static PcProfileTime s_profileTicks[PCP_COUNT];
static unsigned s_profileCalls[PCP_COUNT];
static struct {
    PcProfileTime frame, ticks[PCP_COUNT];
    unsigned frames, calls[PCP_COUNT];
#ifdef VH_VITA_DIAGNOSTICS
    PcProfileTime durations[120], worst, worstDraw, worstWait, worstAudio;
    unsigned worstTick, intervals;
    PcProfileTime cadenceSum, cadenceWorst;
    PcVitaLogStats log;
    PcProfileTime maxLogGap;
#endif
} s_profileWindow;
static int s_profileMovie;
static double s_profileMsPerTick;
static unsigned s_profileTick;
#ifdef VH_VITA_DIAGNOSTICS
int g_pcAudioBypass;
static char s_slowOverlay[64];
static PcProfileTime s_overlayUntil;
static PcProfileTime s_prevStart, s_prevEnd, s_beforeWork, s_gapBefore, s_cadence;
static PcVitaLogStats s_logStart, s_previousLog;

static void ReportClocks(void) {
    int cpu = scePowerGetArmClockFrequency(), bus = scePowerGetBusClockFrequency();
    int gpu = scePowerGetGpuClockFrequency(), xbar = scePowerGetGpuXbarClockFrequency();
    static int saved[4];
    if (cpu == saved[0] && bus == saved[1] && gpu == saved[2] && xbar == saved[3]) return;
    saved[0] = cpu; saved[1] = bus; saved[2] = gpu; saved[3] = xbar;
    PC_LOG("[clocks] MHz CPU=%d BUS=%d GPU=%d XBAR=%d\n", cpu, bus, gpu, xbar);
}
const char *PC_ProfileSlowOverlay(void) {
    return s_slowOverlay[0] && PC_ProfileNow() < s_overlayUntil ? s_slowOverlay : NULL;
}
#endif

PcProfileTime PC_ProfileNow(void) {
#ifdef __vita__
    return sceKernelGetProcessTimeWide();
#else
    return SDL_GetPerformanceCounter();
#endif
}

void PC_ProfileInit(void) {
    const char *setting = getenv("VH_PROFILE");
    if (setting && (!strcmp(setting, "1") || !strcmp(setting, "2")))
        g_pcProfileSetting = atoi(setting);
#ifdef __vita__
#ifdef VH_VITA_DIAGNOSTICS
    if (!setting || strcmp(setting, "0") != 0)
        if (g_pcProfileSetting == 0) g_pcProfileSetting = 1;
    ReportClocks();
    const char *bypass = getenv("VH_AUDIO_BYPASS");
    g_pcAudioBypass = bypass && !strcmp(bypass, "1");
    PC_LOG("[audio] gameplay bypass=%d (movie XA retained)\n", g_pcAudioBypass);
#else
    if (!setting) g_pcProfileSetting = 1;
#endif
    PC_LOG("[profile] initial mode=%d\n", g_pcProfileSetting);
    s_profileMsPerTick = 0.001;
#else
    s_profileMsPerTick = 1000.0 / SDL_GetPerformanceFrequency();
#endif
}

void PC_ProfileAdd(PcProfilePhase phase, PcProfileTime start) {
    s_profileTicks[phase] += PC_ProfileNow() - start;
    s_profileCalls[phase]++;
}

#ifdef VH_VITA_DIAGNOSTICS
static int CompareDuration(const void *left, const void *right) {
    PcProfileTime a = *(const PcProfileTime *)left, b = *(const PcProfileTime *)right;
    return (a > b) - (a < b);
}
#endif

static void ProfileReport(void) {
    static const char *const names[] = {
        "raster+OT", "native raster (in OT)", "VRAM", "convert+overlay", "upload",
        "SDL render+present", "pacing", "delay (in pacing)",
        "audio", "STR read", "MDEC decode", "MDEC color", "GXM submit", "GXM sync", "GXM upload",
        "GXM readback", "GXM translucent submit", "translucent software raster",
        "AddPrim", "GTE transform", "sample", "blend+write", "logic incl. nested calls", "mask effect incl. VRAM", "AvPlayer", "SPU mix",
        "SPU voices sampled", "SPU interpolation sampled", "SPU reverb sampled",
        "SPU sequencer", "SPU AL queue", "SPU AL buffer", "XA decode", "XA disc I/O",
        "XA AL queue", "XA AL buffer", "XA pump", "GXM seed", "GXM patch", "GXM atlas", "OT decode", "OT staging",
        "GXM acquire", "GXM queue", "GXM end scene", "GXM finish", "GXM 2x submit", "GXM 2x patch",
        "OT core incl. HD", "wide pass", "GXM composition queue", "atlas lookup sampled"
    };
    unsigned i;
    double perFrame = s_profileMsPerTick / s_profileWindow.frames;
    PcProfileTime measured = 0;
    for (i = 0; i < PCP_COUNT; i++) {
        if (i != PCP_MDEC_COLOR && i != PCP_RASTER && i != PCP_DELAY &&
            i < PCP_GXM_SUBMIT)
            measured += s_profileWindow.ticks[i];
    }
    if (g_pcProfile) {
    PC_LOG( "[profile] %s %u ticks, %.2f ms/tick, logic+geometry+other ~%.2f ms\n",
            s_profileMovie ? "FMV" : "game", s_profileWindow.frames,
            s_profileWindow.frame * perFrame,
            s_profileWindow.frame > measured ? (s_profileWindow.frame - measured) * perFrame : 0.0);
    PC_LOG( "[profile] ms/tick");
    for (i = 0; i < PCP_SUBMIT; i++) {
        if (s_profileWindow.calls[i])
            PC_LOG( " | %s %.2f", names[i], perFrame * s_profileWindow.ticks[i]);
    }
    PC_LOG("\n");
#ifdef VH_VITA_HIRES_FAST
    PC_LOG("[hires-profile] ms/tick extra GXM submit=%.2f mapped patch=%.2f (waits in GXM sync)\n",
           perFrame * s_profileWindow.ticks[PCP_GXM_HIRES], perFrame * s_profileWindow.ticks[PCP_GXM_HIRES_PATCH]);
#endif
#ifdef VH_VITA_WIDESCREEN
    PcProfileTime drawCore = s_profileWindow.ticks[PCP_GXM_DRAW_CORE];
    PcProfileTime mirror = s_profileWindow.ticks[PCP_GXM_HIRES];
    PC_LOG("[render-passes] ms/tick nativeOT=%.2f hdReplay=%.2f hdPatchNested=%.2f wing=%.2f composeQueue=%.2f"
           " (CPU elapsed, GPU sync overlaps)\n",
           perFrame * (drawCore > mirror ? drawCore - mirror : 0), perFrame * mirror,
           perFrame * s_profileWindow.ticks[PCP_GXM_HIRES_PATCH],
           perFrame * s_profileWindow.ticks[PCP_GXM_WIDE],
           perFrame * s_profileWindow.ticks[PCP_GXM_COMPOSE]);
#endif
    }
#ifdef VH_VITA_DIAGNOSTICS
    unsigned n = s_profileWindow.frames;
    qsort(s_profileWindow.durations, n, sizeof(PcProfileTime), CompareDuration);
    PC_LOG("[frame-time] ms p50=%.2f p95=%.2f p99=%.2f worst=%.2f tick=%u"
           " worstOT=%.2f worstSync=%.2f worstAudio=%.2f\n",
           s_profileWindow.durations[(n * 50 + 99) / 100 - 1] * s_profileMsPerTick,
           s_profileWindow.durations[(n * 95 + 99) / 100 - 1] * s_profileMsPerTick,
           s_profileWindow.durations[(n * 99 + 99) / 100 - 1] * s_profileMsPerTick,
           s_profileWindow.worst * s_profileMsPerTick, s_profileWindow.worstTick,
           s_profileWindow.worstDraw * s_profileMsPerTick, s_profileWindow.worstWait * s_profileMsPerTick,
           s_profileWindow.worstAudio * s_profileMsPerTick);
    PC_LOG("[cadence] profile=%d start-to-start mean=%.2f max=%.2f ms gapMax=%.2f ms"
           " priorLog open/write/close=%llu/%llu/%llu us flushes=%u\n",
           g_pcProfile,
           s_profileWindow.intervals ? s_profileWindow.cadenceSum * s_profileMsPerTick / s_profileWindow.intervals : 0.0,
           s_profileWindow.cadenceWorst * s_profileMsPerTick, s_profileWindow.maxLogGap * s_profileMsPerTick,
           (unsigned long long)s_profileWindow.log.open, (unsigned long long)s_profileWindow.log.write,
           (unsigned long long)s_profileWindow.log.close, s_profileWindow.log.flushes);
    if (g_pcProfile)
        PC_LOG("[log-cost] records=%u mainFormatUs=%llu mainQueueUs=%llu asyncIoUs=%u\n",
               s_profileWindow.log.records, (unsigned long long)s_profileWindow.log.format,
               (unsigned long long)s_profileWindow.log.enqueue, s_profileWindow.log.asyncIo);
    ReportClocks();
#ifdef VH_SPU_ASYNC
    PC_MulticoreReport(n, s_profileWindow.frame * perFrame, s_profileWindow.ticks[PCP_GXM_SYNC] * perFrame,
                       s_profileWindow.ticks[PCP_DELAY] * perFrame);
#ifdef VH_MULTICORE_V2
    PC_VitaRenderWorkerReport(1);
#endif
#endif
#ifdef VH_XA_PREFETCH_WORKER
    PC_XaPrefetchReport();
#endif
    if (g_pcProfile) PC_LOG("[audio-profile] ms/tick mix=%.2f blocks=%u/%u seq=%.2f spuAL=%.2f"
           " xaDecode=%.2f xaIO=%.2f xaAL=%.2f\n",
           perFrame * s_profileWindow.ticks[PCP_SPU_MIX], s_profileWindow.calls[PCP_SPU_MIX],
           s_profileWindow.frames, perFrame * s_profileWindow.ticks[PCP_SPU_SEQ],
           perFrame * (s_profileWindow.ticks[PCP_SPU_BUFFER] + s_profileWindow.ticks[PCP_SPU_QUEUE]),
           perFrame * s_profileWindow.ticks[PCP_XA_DECODE], perFrame * s_profileWindow.ticks[PCP_XA_IO],
           perFrame * (s_profileWindow.ticks[PCP_XA_BUFFER] + s_profileWindow.ticks[PCP_XA_QUEUE]));
#endif
    if (g_pcProfile == 2) {
        PC_LOG( "[profile] sampled ns/call");
        for (i = PCP_SUBMIT; i < PCP_COUNT; i++) {
            if (s_profileWindow.calls[i])
                PC_LOG( " | %s %.0f (%u)", names[i],
                        s_profileWindow.ticks[i] * s_profileMsPerTick * 1e6 / s_profileWindow.calls[i],
                        s_profileWindow.calls[i]);
        }
        PC_LOG("\n");
    }
    memset(&s_profileWindow, 0, sizeof(s_profileWindow));
}

PcProfileTime PC_ProfileBeginFrame(void) {
#ifdef VH_VITA_DIAGNOSTICS
    s_beforeWork = PC_ProfileNow();
    s_logStart = PC_VitaLogStats();
    PC_VitaLogBeginBatch();
#endif
    if (g_pcProfile != g_pcProfileSetting) {
        if (s_profileWindow.frames) ProfileReport();
        g_pcProfile = g_pcProfileSetting;
        PC_LOG( "[profile] mode=%d\n", g_pcProfile);
    }
#ifdef __vita__
    if (g_pcProfile) { PC_SlowPacketsReset(); PC_VitaGpuTickBegin(); }
#endif
#ifdef VH_VITA_DIAGNOSTICS
    PcProfileTime start = PC_ProfileNow();
    s_gapBefore = s_prevEnd ? s_beforeWork - s_prevEnd : 0;
    s_cadence = s_prevStart ? start - s_prevStart : 0;
    s_prevStart = start;
    if (TrcRecording() && TrcRecordingGxm()) {
        u32 tick = s_profileTick + 1;
        TrcWrite('T', &tick, sizeof(tick), NULL, 0);
    }
    return start;
#else
    return PC_PROFILE_START();
#endif
}

void PC_ProfileFrame(PcProfileTime start, int movie) {
    unsigned i;
    PcProfileTime elapsed;
    if (!start) {
#ifdef VH_VITA_DIAGNOSTICS
        PC_VitaLogEndBatch();
#endif
        return;
    }
    elapsed = PC_ProfileNow() - start;
#ifdef __vita__
    static PcProfileTime last[2];
    static unsigned frames, slowCount[2];
    frames++;
    unsigned band = elapsed >= 100000;
    if (frames == 1)
        PC_LOG("[profile] first tick completed in %u us\n", (unsigned)elapsed);
#ifdef VH_VITA_DIAGNOSTICS
    PcProfileTime *t = s_profileTicks;
    /* DRAW includes CPU raster and GPU preparation. Pacing and VRAM calls
     * can also contain GPU waits. Rank those buckets before their parents. */
    PcProfileTime accounted = t[PCP_DRAW] + t[PCP_PACING] + t[PCP_AUDIO] +
        t[PCP_PRESENT] + t[PCP_CONVERT] + t[PCP_UPLOAD] + t[PCP_VRAM] +
        t[PCP_SECTOR_READ] + t[PCP_MDEC_DECODE];
    const struct { const char *label; PcProfileTime us; } candidate[] = {
        {"GPU WAIT", t[PCP_GXM_SYNC]}, {"CPU RASTER", t[PCP_RASTER]},
        {"GPU SUBMIT", t[PCP_GXM_SUBMIT]}, {"GPU READBACK", t[PCP_GXM_READBACK]},
        {"GPU UPLOAD", t[PCP_GXM_UPLOAD]}, {"PACING", t[PCP_PACING]},
        {"AUDIO", t[PCP_AUDIO]}, {"PRESENT", t[PCP_PRESENT]},
        {"VRAM", t[PCP_VRAM]}, {"DISC", t[PCP_SECTOR_READ]},
        {"MDEC", t[PCP_MDEC_DECODE]}, {"MASK EFFECT", t[PCP_MASK_EFFECT]},
        {"LOGIC OTHER", elapsed > accounted ? elapsed - accounted : 0},
    };
    if (g_pcProfile && elapsed >= 50000) {
        unsigned largest = 0;
        for (unsigned i = 1; i < sizeof(candidate) / sizeof(*candidate); i++)
            if (candidate[i].us > candidate[largest].us) largest = i;
        snprintf(s_slowOverlay, sizeof(s_slowOverlay), "%u MS  %s %u MS",
                 (unsigned)(elapsed / 1000), candidate[largest].label,
                 (unsigned)(candidate[largest].us / 1000));
        s_overlayUntil = start + elapsed + 1500000;
    }
#endif
    if (elapsed >= 50000) slowCount[band]++;
    if (g_pcProfile && elapsed >= 50000 && start + elapsed - last[band] >= 1000000) {
        static const char *const phase[] = {"OT","raster","VRAM","convert","upload","present","pace","delay","audio","sector","MDEC","MDECcolor","submit","sync","atlasUpload","readback","blendSubmit","softBlend"};
        last[band] = start + elapsed;
        PC_LOG("[slow] frame=%u %s %u us band=%s count=%u",frames,movie?"movie":"game",(unsigned)elapsed,band?"100ms+":"50-100ms",slowCount[band]);
        slowCount[band]=0;
        for (unsigned i=0; i<sizeof(phase)/sizeof(*phase); i++)
            if (s_profileTicks[i]) PC_LOG(" %s=%u",phase[i],(unsigned)s_profileTicks[i]);
        PC_LOG(" maskEffectInclusive=%u maskCalls=%u", (unsigned)s_profileTicks[PCP_MASK_EFFECT],
               s_profileCalls[PCP_MASK_EFFECT]);
        PC_LOG(" logicInclusive=%u gteSampleUs=%u gteSamples=%u gteEstimateUs=%u",
               (unsigned)s_profileTicks[PCP_LOGIC], (unsigned)s_profileTicks[PCP_GTE],
               s_profileCalls[PCP_GTE], (unsigned)(64 * s_profileTicks[PCP_GTE]));
        static const char *const details[] = {
            "avplayer","spuMix","voicesSample","interpSample","reverbSample","spuSeq",
            "spuQueue","spuBuffer","xaDecode","xaIO","xaQueue","xaBuffer","xaPump",
            "seedUpload","patchUpload","atlasFill","otDecode","otStage",
            "targetAcquire","driverQueue","endScene","gpuFinish","hiresSubmit","hiresPatch"
        };
        for (unsigned i = PCP_AVPLAYER; i < PCP_AVPLAYER + sizeof(details) / sizeof(*details); i++)
            if (s_profileCalls[i]) PC_LOG(" %s=%u/%u", details[i-PCP_AVPLAYER],
                                        (unsigned)s_profileTicks[i], s_profileCalls[i]);
#ifdef VH_VITA_DIAGNOSTICS
        PC_LOG(" prevGap=%u startInterval=%u prevLog=%u/%u/%u/%u",
               (unsigned)s_gapBefore, (unsigned)s_cadence, (unsigned)s_previousLog.open,
               (unsigned)s_previousLog.write, (unsigned)s_previousLog.close, s_previousLog.flushes);
#endif
        PC_VitaGpuTickReport();
        PC_SlowPacketsReport();
        PC_LOG("\n");
    }
#endif
    if (s_profileWindow.frames && s_profileMovie != movie) ProfileReport();
    s_profileMovie = movie;
    s_profileTick++;
#ifdef VH_VITA_DIAGNOSTICS
    s_profileWindow.durations[s_profileWindow.frames] = elapsed;
    if (s_cadence) {
        s_profileWindow.intervals++;
        s_profileWindow.cadenceSum += s_cadence;
        if (s_cadence > s_profileWindow.cadenceWorst) s_profileWindow.cadenceWorst = s_cadence;
    }
    if (s_gapBefore > s_profileWindow.maxLogGap) s_profileWindow.maxLogGap = s_gapBefore;
    s_profileWindow.log.open += s_previousLog.open;
    s_profileWindow.log.write += s_previousLog.write;
    s_profileWindow.log.close += s_previousLog.close;
    s_profileWindow.log.flushes += s_previousLog.flushes;
    s_profileWindow.log.format += s_previousLog.format;
    s_profileWindow.log.enqueue += s_previousLog.enqueue;
    s_profileWindow.log.asyncIo += s_previousLog.asyncIo;
    s_profileWindow.log.records += s_previousLog.records;
    if (elapsed >= s_profileWindow.worst) {
        s_profileWindow.worst = elapsed;
        s_profileWindow.worstTick = s_profileTick;
        s_profileWindow.worstDraw = s_profileTicks[PCP_DRAW];
        s_profileWindow.worstWait = s_profileTicks[PCP_GXM_SYNC];
        s_profileWindow.worstAudio = s_profileTicks[PCP_AUDIO];
    }
#endif
    s_profileWindow.frame += elapsed;
    s_profileWindow.frames++;
    for (i = 0; i < PCP_COUNT; i++) {
        s_profileWindow.ticks[i] += s_profileTicks[i];
        s_profileWindow.calls[i] += s_profileCalls[i];
    }
    memset(s_profileTicks, 0, sizeof(s_profileTicks));
    memset(s_profileCalls, 0, sizeof(s_profileCalls));
    if (s_profileWindow.frames >= 120) ProfileReport();
#ifdef VH_VITA_DIAGNOSTICS
    s_prevEnd = start + elapsed;
    PC_VitaLogEndBatch();
    PcVitaLogStats finished = PC_VitaLogStats();
    s_previousLog = (PcVitaLogStats){finished.open - s_logStart.open,
        finished.write - s_logStart.write, finished.close - s_logStart.close,
        finished.flushes - s_logStart.flushes, finished.format - s_logStart.format,
        finished.enqueue - s_logStart.enqueue, finished.asyncIo - s_logStart.asyncIo,
        finished.records - s_logStart.records};
#endif
}
#endif

/* Diagnostic FPS logging (VH_FPS_LOG=1): counts real VSync() *calls* (once per UpdateEngine()
 * tick / display swap), separately from the inner mode-driven wait loop, and prints
 * calls-per-real-second to stderr, tagged with the last VSync mode seen. */
static Uint32 s_fpsWindowStart = 0;
static int s_fpsWindowCalls = 0;
static int s_fpsLastMode = -2;

/* Camera-target full-watch-log (VH_CAM_LOG=1): mirrors a BizHawk RAM-watch capture field-for-field
 * so the two CSVs diff at matching game-state checkpoints (bmFuncIdx/bmState/bmState2) rather than
 * by raw frame number -- the BattleMgr state machine is common code on both platforms. */

/* One deliberate column difference: a raw PS1 address is meaningless as a cross-platform value,
 * so this logs the target's own gObjectArray index (targetObjIdx) instead -- identifies WHICH
 * object is the target without a nonsensical address diff; targetX/Y/Z stay real coordinates. */
static FILE *s_camTraceFile = NULL;

static s32 FindCameraObjIdx(s16 *outFuncIdx) {
    for (s32 i = 0; i < OBJ_DATA_CT; i++) {
        s16 f = gObjectArray[i].functionIndex;
        if (f == OBJF_ATTACK_CAMERA || f == OBJF_FOCUS_CAMERA || f == OBJF_FOCUS_CAMERA_WIDE) {
            *outFuncIdx = f;
            return i;
        }
    }
    *outFuncIdx = -1;
    return -1;
}

static s32 ObjPtrToIdx(struct Object *p) {
    if (p == NULL) return -1;
    ptrdiff_t d = p - gObjectArray;
    if (d < 0 || d >= OBJ_DATA_CT) return -1;
    return (s32)d;
}

/* Per-sprite pipeline log, enabled by VH_SPRITE_LOG. */
static FILE *s_spriteFateFile = NULL;
void PC_DebugSpriteLog(int tileX, int tileZ, int winX, int winZ, int mapSX, int mapSZ,
                       int culled, int gfxIdx, int sx, int sy, int otz, int otIdx) {
    static int enabled = -1;
    if (enabled < 0) enabled = (getenv("VH_SPRITE_LOG") != NULL) ? 1 : 0;
    if (!enabled) return;
    if (s_spriteFateFile == NULL) {
        s_spriteFateFile = fopen("vh_sprite_fate.csv", "w");
        if (s_spriteFateFile == NULL) { enabled = 0; return; }
        fprintf(s_spriteFateFile,
                "frame,tileX,tileZ,winX,winZ,mapSX,mapSZ,inWindowX,inWindowZ,"
                "culled,gfxIdx,sx,sy,otz,otIdx,ofx,ofy,h,rt00,rt02,rt22,trx,trz,terrainOtz,zsf4\n");
    }
    /* also compute the window-membership per axis to make the cull reason obvious */
    int inX = (tileX >= winX && tileX <= mapSX + winX - 1);
    int inZ = (tileZ >= winZ && tileZ <= mapSZ + winZ - 1);
    /* GTE projection state used for THIS sprite (ofx/ofy are stored <<16; report >>16 too) */
    int ofx = 0, ofy = 0; int h = 0, rt00 = 0, rt02 = 0, rt22 = 0, trx = 0, trz = 0;
    PC_GteDebugState(&ofx, &ofy, &h, &rt00, &rt02, &rt22, &trx, &trz);
    fprintf(s_spriteFateFile, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",
            VSync(-1), tileX, tileZ, winX, winZ, mapSX, mapSZ, inX, inZ,
            culled, gfxIdx, sx, sy, otz, otIdx,
            (int)(ofx >> 16), (int)(ofy >> 16), h, rt00, rt02, rt22, trx, trz,
            PC_GteLastOtz(), PC_GteZsf4());
    fflush(s_spriteFateFile);
}

/* Per event-entity anim-set probe (build SPRITE_LOG=1, enable VH_SPRITE_LOG). Dumps each event
 * entity's baseAnimSet/altAnimSet pointer, the animSet actually used, animIdx, facing, animData,
 * and resulting gfxIdx + tile. Deduped per object slot: only writes a row on a gfxIdx change. */
static FILE *s_evtEntFile = NULL;
void PC_DebugEvtEntityLog(int objIdx, int tileX, int tileZ, const void *base, const void *alt,
                          const void *cur, int animIdx, int facing, const void *animData,
                          int gfxIdx, int usingAlt, int runState, int opcode, int cmdState,
                          int cmdOff, int cmdArg) {
    static int enabled = -1;
    static int lastGfx[1024], lastOp[1024], lastState[1024];
    static unsigned char seen[1024];
    if (enabled < 0) enabled = (getenv("VH_SPRITE_LOG") != NULL) ? 1 : 0;
    if (!enabled) return;
    if (objIdx >= 0 && objIdx < 1024) {
        /* log when the sprite OR the command-processing state changes (so we catch the
         * command each entity is parked on, not just gfx changes) */
        if (seen[objIdx] && lastGfx[objIdx] == gfxIdx && lastOp[objIdx] == opcode && lastState[objIdx] == runState) return;
        seen[objIdx] = 1; lastGfx[objIdx] = gfxIdx; lastOp[objIdx] = opcode; lastState[objIdx] = runState;
    }
    if (s_evtEntFile == NULL) {
        s_evtEntFile = fopen("vh_evt_entity.csv", "w");
        if (s_evtEntFile == NULL) { enabled = 0; return; }
        fprintf(s_evtEntFile,
                "frame,objIdx,tileX,tileZ,baseAnimSet,altAnimSet,animSetUsed,animIdx,facing,animData,gfxIdx,usingAlt,runState,opcode,cmdState,cmdOff,cmdArg\n");
    }
    fprintf(s_evtEntFile, "%d,%d,%d,%d,%p,%p,%p,%d,%d,%p,%d,%d,%d,%d,%d,%d,%d\n",
            VSync(-1), objIdx, tileX, tileZ, base, alt, cur, animIdx, facing, animData, gfxIdx, usingAlt,
            runState, opcode, cmdState, cmdOff, cmdArg);
    fflush(s_evtEntFile);
}

/* AI spell-target scoring log (build AI_LOG=1, enable VH_AI_LOG). One line per candidate target
 * scored in AI_ScoreSpellTargets; highest SCORE wins. ADV = -gAdvantage[caster.advantage]
 * [target.advantage]: a high raw gAdvantage is a poor matchup, so it SUBTRACTS from the score. */
static FILE *s_aiLogFile = NULL;
void PC_DebugAiTargetLog(int casterName, int casterAdv, int casterLvl,
                         int tgtName, int tgtClass, int tgtAdv, int tgtLvl, int tgtHpFrac,
                         int lvlTerm, int hpTerm, int advTerm, int advRaw, int terrTerm,
                         int magSusc, int magTerm, int score) {
    static int enabled = -1;
    if (enabled < 0) enabled = (getenv("VH_AI_LOG") != NULL) ? 1 : 0;
    if (!enabled) return;
    if (s_aiLogFile == NULL) {
        s_aiLogFile = fopen("vh_ai_log.txt", "w");
        if (s_aiLogFile == NULL) { enabled = 0; return; }
    }
    /* magSusc: 1=resistant .. 5=weak. magTerm = F3 (magSusc-3)*K applied to the score (0 if K unset /
     * Normal mode). SCORE already includes magTerm. */
    fprintf(s_aiLogFile,
            "f=%d caster[name=%d adv=%d lvl=%d] -> target[name=%d class=%d adv=%d lvl=%d hpFrac=%d]"
            "  terms: base=+280 lvl=%+d hp=%+d ADV=%+d(gAdv=%d) terr=%+d magSusc=%d magTerm=%+d  = SCORE %d\n",
            VSync(-1), casterName, casterAdv, casterLvl,
            tgtName, tgtClass, tgtAdv, tgtLvl, tgtHpFrac,
            lvlTerm, hpTerm, advTerm, advRaw, terrTerm, magSusc, magTerm, score);
    fflush(s_aiLogFile);
}

/* Dumps the AI's top-level spell decision in Objf570_AI_ChooseAction case 0: every input that can
 * force the melee branch (state 1) vs cast (state 2/4), plus the chosen state. Zeroing inputs:
 * spells[]==SPELL_NULL, mp < gSpells[spell].mpCost. */
static FILE *s_aiDecFile = NULL;
void PC_DebugAiDecisionLog(int name, int cls, int team, int lvl, int mp, int maxMp,
                           int spell0, int spell1, int cost0, int cost1,
                           int effect0, int effect1, int effA, int effB, int state) {
    static int enabled = -1;
    if (enabled < 0) enabled = (getenv("VH_AI_LOG") != NULL) ? 1 : 0;
    if (!enabled) return;
    if (s_aiDecFile == NULL) {
        s_aiDecFile = fopen("vh_ai_decision.csv", "w");
        if (s_aiDecFile == NULL) { enabled = 0; return; }
        fprintf(s_aiDecFile, "name,class,team,level,mp,maxMp,spell0,spell1,mpCost0,mpCost1,"
                             "exEffect0,exEffect1,spellEffectA,spellEffectB,chosenState\n");
    }
    fprintf(s_aiDecFile, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",
            name, cls, team, lvl, mp, maxMp, spell0, spell1, cost0, cost1,
            effect0, effect1, effA, effB, state);
    fflush(s_aiDecFile);
}

/* Dumps the game state-machine fields for freeze diagnosis (called from the SIGUSR1 handler in
 * pc_bootstrap.c). A "freeze" where the frame loop keeps ticking is a state stuck waiting on a
 * condition; these fields say which state/scene/map it is stuck in. */

/* Logs every PerformAudioCommand, decoding the 0x?00 opcode nibble for readability, so a missing
 * audio trigger is distinguishable from one that fired but never reached the audio layer. Build
 * AUDIO_CMD_LOG=1, enable VH_AUDIO_LOG. */
void PC_DebugAudioCmdLog(int cmd, int enabled) {
    static int en = -1;
    static FILE *f = NULL;
    if (en < 0) en = (getenv("VH_AUDIO_LOG") != NULL) ? 1 : 0;
    if (!en) return;
    if (f == NULL) {
        f = fopen("vh_audio_cmd.csv", "w");
        if (f == NULL) { en = 0; return; }
        fprintf(f, "t_ms,cmd_hex,op,id,audioEnabled\n");
    }
    {
        int op = (cmd >> 8) & 0xff, id = cmd & 0xff;
        const char *name = op == 0 ? "PARAMLESS" : op == 2 ? "PLAY_SEQ" : op == 3 ? "PLAY_XA"
                         : op == 5 || op == 6 || op == 7 ? "SFX" : op == 0x13 ? "PREPARE_XA" : "?";
        fprintf(f, "%u,0x%04x,%s,%d,%d\n", VSync(-1), cmd, name, id, enabled);
        fflush(f);
    }
}

void PC_DumpGameState(int fd) {
    (void)fd;
    fprintf(stderr,
        "gState: primary=%d secondary=%d state3=%d state4=%d state6=%d state7=%d "
        "scene=%d mapNum=%d movieIdx=%d inEvent=%d\n",
        (int)gState.primary, (int)gState.secondary, (int)gState.state3, (int)gState.state4,
        (int)gState.state6, (int)gState.state7, (int)gState.scene, (int)gState.mapNum,
        (int)gState.movieIdxToPlay, (int)gState.inEvent);
    fflush(stderr);
}

/* On-screen camera readout, mirroring a RAM-watch style overlay. Called from libgpu.c right
 * before the present, so the label matches the frame being shown. Rendered by pc_gpu_window.c
 * only when VH_CAM_OSD is set. */
void PC_UpdateCamOsd(void) {
    static int enabled = -1;
    if (enabled < 0) enabled = getenv("VH_CAM_OSD") != NULL;
    if (!enabled) return;
    snprintf(g_camOsdText, sizeof(g_camOsdText), "PIT:%d YAW:%d X:%d Z:%d FRD:%d",
             gCameraRotation.vx, gCameraRotation.vy, gCameraPos.vx, gCameraPos.vz,
             gState.fieldRenderingDisabled);
}

static void LogCameraTraceRow(void) {
    static int enabled = -1;
    if (enabled < 0) enabled = (getenv("VH_CAM_LOG") != NULL) ? 1 : 0;   /* opt-in; off for end users */
    if (!enabled) return;
    if (s_camTraceFile == NULL) {
        s_camTraceFile = fopen("vh_camera_target_full_watch_log_pc.csv", "w");
        if (s_camTraceFile == NULL) return;
        fprintf(s_camTraceFile,
                "frame,primary,bmFuncIdx,bmState,bmState2,"
                "camPosX,camPosY,camPosZ,camRotX,camRotY,camZoomZ,"
                "camObjIdx,camObjFuncIdx,camObjState,targetObjIdx,targetX,targetY,targetZ,"
                /* winOriginX/Z is the render-window origin (gMapViewOriginX/Z) the terrain window
                 * and sprite key off; camDirQuad is the yaw quadrant RenderField selects;
                 * startCurX/Z/Y is gMapCursorStartingPos[mapNum] read at runtime. */

                /* fieldRenderDisabled (gState) is 0 only once the field actually draws -- the un-
                 * blank moment; fadeLevel is gScreenFade's Objf795 fade level (255=black..0=full
                 * brightness), the fade-in ramp. -1 fadeLevel means no active gScreenFade object. */
                "winOriginX,winOriginZ,camDirQuad,startCurX,startCurZ,startCurY,"
                /* live map cursor is the AI-turn camera-focus target CenterCamera eases toward. */
                "mapCursorX,mapCursorZ,"
                "fieldRenderDisabled,fadeLevel\n");
    }

    s16 bmFuncIdx = -1, bmState = -1, bmState2 = -1;
    for (s32 i = 0; i < OBJ_DATA_CT; i++) {
        if (gObjectArray[i].functionIndex == OBJF_BATTLE_MGR) {
            bmFuncIdx = gObjectArray[i].functionIndex;
            bmState = gObjectArray[i].state;
            bmState2 = gObjectArray[i].state2;
            break;
        }
    }

    s16 camObjFuncIdx = -1;
    s32 camObjIdx = FindCameraObjIdx(&camObjFuncIdx);
    s16 camObjState = -1;
    s32 targetObjIdx = -1;
    s16 targetX = -1, targetY = -1, targetZ = -1;
    if (camObjIdx >= 0) {
        Object *camObj = &gObjectArray[camObjIdx];
        camObjState = camObj->state;
        struct Object *target = (camObjFuncIdx == OBJF_ATTACK_CAMERA)
                                     ? camObj->d.objf017.sprite
                                     : camObj->d.objf026.target;
        targetObjIdx = ObjPtrToIdx(target);
        if (targetObjIdx >= 0) {
            targetX = gObjectArray[targetObjIdx].x1.n;
            targetY = gObjectArray[targetObjIdx].y1.n;
            targetZ = gObjectArray[targetObjIdx].z1.n;
        }
    }

    s16 camDirQuad = (s16)((gCameraRotation.vy & 0xfff) >> 10);
    /* mapNum can be out of the 0..BATTLE_CT-1 range briefly outside a battle; clamp the read. */
    s16 startCurX = -1, startCurZ = -1, startCurY = -1;
    if (gState.mapNum < BATTLE_CT) {   /* mapNum is u8: no negative range to clamp */
        startCurX = gMapCursorStartingPos[gState.mapNum].x;
        startCurZ = gMapCursorStartingPos[gState.mapNum].z;
        startCurY = gMapCursorStartingPos[gState.mapNum].y;
    }

    s16 fadeLevel = (gScreenFade != NULL) ? gScreenFade->d.objf795.fade : -1;

    fprintf(s_camTraceFile,
            "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",
            VSync(-1), gState.primary, bmFuncIdx, bmState, bmState2,
            gCameraPos.vx, gCameraPos.vy, gCameraPos.vz,
            gCameraRotation.vx, gCameraRotation.vy, gCameraZoom.vz,
            camObjIdx, camObjFuncIdx, camObjState, targetObjIdx, targetX, targetY, targetZ,
            gMapViewOriginX, gMapViewOriginZ, camDirQuad, startCurX, startCurZ, startCurY,
            gMapCursorX, gMapCursorZ,
            gState.fieldRenderingDisabled, fadeLevel);
    fflush(s_camTraceFile);
}

/* AI-decision-chain trace (VH_AI_LOG): logs BattleMgr's AI decision chain (Objf570_AI_ChooseAction
 * -> Objf40x/Objf589) that gates the blue movement overlay. See docs/pc-port/subsystems/kernel.md,
 * "The AI throttle". */
extern u8 gAiPlanReady; /* BattleMgr state-6 release flag (battle.h) */
extern u8 gAiPlanDone; /* Objf570 sub-object hand-off flag (battle/ai.c) */
extern int g_aiVisitCount[8]; /* cumulative GetRCnt visits per AI range (libkernel.c); for calibration */
static FILE *s_aiChainFile = NULL;

static void LogAiChainRow(void) {
    static int enabled = -1;
    if (enabled < 0) enabled = (getenv("VH_AI_LOG") != NULL) ? 1 : 0;
    if (!enabled) return;
    if (s_aiChainFile == NULL) {
        s_aiChainFile = fopen("vh_ai_chain_pc.csv", "w");
        if (s_aiChainFile == NULL) return;
        fprintf(s_aiChainFile,
                "frame,primary,bmState,bmState2,showBlue,D468,D480,"
                "ai570Idx,ai570State,ai570State2,subFuncIdx,subState,subState2,"
                "camPosX,camPosZ,mapCursorX,mapCursorZ,"
                /* cumulative GetRCnt visits per AI range: diff across an AI phase = visits_per_scan */
                "vIsLag,v570,v400,v401,v402,v403,v404,v589\n");
    }

    s16 bmState = -1, bmState2 = -1;
    s16 ai570Idx = -1, ai570State = -1, ai570State2 = -1;
    s16 subFuncIdx = -1, subState = -1, subState2 = -1;
    for (s32 i = 0; i < OBJ_DATA_CT; i++) {
        s16 fi = gObjectArray[i].functionIndex;
        if (fi == OBJF_BATTLE_MGR) {
            bmState = gObjectArray[i].state;
            bmState2 = gObjectArray[i].state2;
        } else if (fi == OBJF_AI_CHOOSE_ACTION) {
            ai570Idx = (s16)i;
            ai570State = gObjectArray[i].state;
            ai570State2 = gObjectArray[i].state2;
        } else if (fi == OBJF_AI_BUILD_SPELL_VALUE_GRID || fi == OBJF_AI_BUILD_ENEMY_PROXIMITY_GRID || fi == OBJF_AI_PLAN_SPELL_CAST ||
                   fi == OBJF_AI_PLAN_ATTACK || fi == OBJF_AI_PLAN_RETREAT || fi == OBJF_AI_MOVE_TO_ESCAPE_POINT) {
            /* the currently-active AI sub-object (first found; the chain runs them one at a time) */
            subFuncIdx = fi;
            subState = gObjectArray[i].state;
            subState2 = gObjectArray[i].state2;
        }
    }

    fprintf(s_aiChainFile,
            "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,"
            "%d,%d,%d,%d,%d,%d,%d,%d\n",
            VSync(-1), gState.primary, bmState, bmState2, gShowBlueMovementGrid,
            gAiPlanReady, gAiPlanDone, ai570Idx, ai570State, ai570State2,
            subFuncIdx, subState, subState2,
            gCameraPos.vx, gCameraPos.vz, gMapCursorX, gMapCursorZ,
            g_aiVisitCount[0], g_aiVisitCount[1], g_aiVisitCount[2], g_aiVisitCount[3],
            g_aiVisitCount[4], g_aiVisitCount[5], g_aiVisitCount[6], g_aiVisitCount[7]);
    fflush(s_aiChainFile);
}

/* rand()-seed full-watch-log (VH_RAND_LOG): mirrors the camera trace's dense, per-tick, state-
 * anchored capture style for the shared PS1-BIOS-LCG rand() state, to diff against a hardware
 * capture and catch any divergence in the shared RNG stream. */
extern u32 GetRandSeedForDebug(void);
static FILE *s_randTraceFile = NULL;

static void LogRandSeedRow(void) {
    static int enabled = -1;
    if (enabled < 0) enabled = (getenv("VH_RAND_LOG") != NULL) ? 1 : 0;   /* opt-in; off for end users */
    if (!enabled) return;
    if (s_randTraceFile == NULL) {
        s_randTraceFile = fopen("vh_rand_seed_full_watch_log_pc.csv", "w");
        if (s_randTraceFile == NULL) return;
        fprintf(s_randTraceFile, "frame,primary,seed\n");
    }
    fprintf(s_randTraceFile, "%d,%d,0x%08x\n", VSync(-1), gState.primary,
            GetRandSeedForDebug());
    fflush(s_randTraceFile);
}

/* Camera-matrix / terrain-OTZ baseline mirror (VH_MTX_LOG): writes the same columns as a BizHawk
 * capture so the two CSVs diff directly on gCameraMatrix.t[] and the rotation submatrix, read at
 * the same post-render point on both sides; align rows by matched camera pose, not frame number. */
static FILE *s_mtxTraceFile = NULL;

static void LogCameraMatrixRow(void) {
    static int enabled = -1;
    if (enabled < 0) enabled = (getenv("VH_MTX_LOG") != NULL) ? 1 : 0;
    if (!enabled) return;

    if (s_mtxTraceFile == NULL) {
        s_mtxTraceFile = fopen("vh_camera_matrix_otz_pc.csv", "w");
        if (s_mtxTraceFile == NULL) return;
        fprintf(s_mtxTraceFile,
                "frame,primary,mapNum,fieldDis,mapScaleEn,"
                "camRotX,camRotY,camRotZ,camPosX,camPosY,camPosZ,"
                "camZoomX,camZoomY,camZoomZ,mapScaleX,mapScaleY,mapScaleZ,"
                "m00,m01,m02,m10,m11,m12,m20,m21,m22,t0,t1,t2\n");
    }

    fprintf(s_mtxTraceFile,
            "%d,%d,%d,%d,%d,"
            "%d,%d,%d,%d,%d,%d,"
            "%d,%d,%d,%d,%d,%d,"
            "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",
            VSync(-1), gState.primary, gState.mapNum, gState.fieldRenderingDisabled,
            gState.enableMapScaling,
            gCameraRotation.vx, gCameraRotation.vy, gCameraRotation.vz,
            gCameraPos.vx, gCameraPos.vy, gCameraPos.vz,
            gCameraZoom.vx, gCameraZoom.vy, gCameraZoom.vz,
            gMapScale.vx, gMapScale.vy, gMapScale.vz,
            gCameraMatrix.m[0][0], gCameraMatrix.m[0][1], gCameraMatrix.m[0][2],
            gCameraMatrix.m[1][0], gCameraMatrix.m[1][1], gCameraMatrix.m[1][2],
            gCameraMatrix.m[2][0], gCameraMatrix.m[2][1], gCameraMatrix.m[2][2],
            gCameraMatrix.t[0], gCameraMatrix.t[1], gCameraMatrix.t[2]);
    fflush(s_mtxTraceFile);
}

/* Terrain OTZ probe (VH_TERRAIN_LOG): RenderMapTile / RenderEdgeMapTile (core/graphics.c) call
 * PC_DebugTerrainTile per drawn tile with post-clamp otz and vertex-0 colour, accumulating per-frame
 * min/max/mean otz and black-tile count (distance-darkening zeroes r0/g0/b0 for otz>=406). */
static FILE *s_terrFile = NULL;
static int s_terrCount = 0, s_terrBlack = 0, s_terrOtzSum = 0;
static int s_terrOtzMin = 0x7fffffff, s_terrOtzMax = 0;
/* GTE state captured on the first tile of the frame (same for every tile that frame):
 * trx/trz = g.tr[0]/g.tr[2] actually loaded at terrain render (the number that bisects
 * "tr too large" vs "vertices too far"); h = projection distance; rt22 = rotation row-2 z. */
static int s_terrTrx = 0, s_terrTrz = 0, s_terrH = 0, s_terrRt22 = 0;

void PC_DebugTerrainTile(int otz, int r0, int g0, int b0) {
    static int enabled = -1;
    if (enabled < 0) enabled = (getenv("VH_TERRAIN_LOG") != NULL) ? 1 : 0;
    if (!enabled) return;
    if (s_terrCount == 0) {
        int ofx, ofy; int h, rt00, rt02, rt22, trx, trz;
        PC_GteDebugState(&ofx, &ofy, &h, &rt00, &rt02, &rt22, &trx, &trz);
        s_terrTrx = trx; s_terrTrz = trz; s_terrH = h; s_terrRt22 = rt22;
    }
    s_terrCount++;
    s_terrOtzSum += otz;
    if (otz < s_terrOtzMin) s_terrOtzMin = otz;
    if (otz > s_terrOtzMax) s_terrOtzMax = otz;
    if (r0 == 0 && g0 == 0 && b0 == 0) s_terrBlack++;
}

static void LogTerrainRow(void) {
    static int enabled = -1;
    if (enabled < 0) enabled = (getenv("VH_TERRAIN_LOG") != NULL) ? 1 : 0;
    if (!enabled) return;

    if (s_terrFile == NULL) {
        s_terrFile = fopen("vh_terrain_otz_pc.csv", "w");
        if (s_terrFile == NULL) return;
        fprintf(s_terrFile, "frame,primary,fieldDis,pitch,yaw,tileCount,"
                            "otzMin,otzMax,otzMean,blackCount,trx,trz,h,rt22\n");
    }
    if (s_terrCount > 0) {
        fprintf(s_terrFile, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",
                VSync(-1), gState.primary, gState.fieldRenderingDisabled,
                gCameraRotation.vx, gCameraRotation.vy,
                s_terrCount, s_terrOtzMin, s_terrOtzMax, s_terrOtzSum / s_terrCount, s_terrBlack,
                s_terrTrx, s_terrTrz, s_terrH, s_terrRt22);
        fflush(s_terrFile);
    }
    s_terrCount = 0; s_terrBlack = 0; s_terrOtzSum = 0;
    s_terrOtzMin = 0x7fffffff; s_terrOtzMax = 0;
}

/* AVSZ sprite-path probe (VH_OBJPRIM4_LOG): AddObjPrim4 (core/object.c) uses RotAverage4 for an
 * AVSZ otz (approx sz3/4), so its sprites interleave with terrain, unlike the raw-sz3
 * RenderUnitSprite path; logs gfx/otz/otIdx/screen-pos for every AddObjPrim4 call. */
static FILE *s_op4File = NULL;

void PC_DebugObjPrim4Log(int gfx, int otz, int otIdx, int sx, int sy, int otOfs) {
    static int enabled = -1;
    if (enabled < 0) enabled = (getenv("VH_OBJPRIM4_LOG") != NULL) ? 1 : 0;
    if (!enabled) return;
    if (s_op4File == NULL) {
        s_op4File = fopen("vh_objprim4.csv", "w");
        if (s_op4File == NULL) return;
        fprintf(s_op4File, "frame,primary,pitch,gfx,otz,otIdx,sx,sy,otOfs\n");
    }
    fprintf(s_op4File, "%d,%d,%d,%d,%d,%d,%d,%d,%d\n",
            VSync(-1), gState.primary, gCameraRotation.vx,
            gfx, otz, otIdx, sx, sy, otOfs);
    fflush(s_op4File);
}

/* Opaque-sprite gfx diagnostic (VH_OPAQUE_GFX_LOG): core/object.c's AddObjPrim* variants take the
 * OPAQUE branch (poly->tpage = gGfxTPageIds[gfx]) when d.sprite.semiTrans==0; logs gfx + resolved
 * tpage + owning functionIndex + screen pos, so a tpage of 0 traces back to its gfx. */
static FILE *s_opgFile = NULL;
void PC_DebugOpaqueGfx(int gfx, int tpage, int fn, int sx, int sy) {
    static int enabled = -1;
    if (enabled < 0) enabled = (getenv("VH_OPAQUE_GFX_LOG") != NULL) ? 1 : 0;
    if (!enabled) return;
    if (s_opgFile == NULL) {
        s_opgFile = fopen("vh_opaque_gfx.csv", "w");
        if (s_opgFile == NULL) return;
        fprintf(s_opgFile, "frame,gfx,tpage,fn,sx,sy\n");
    }
    fprintf(s_opgFile, "%d,%d,0x%04x,%d,%d,%d\n", VSync(-1), gfx, tpage & 0xffff, fn, sx, sy);
    fflush(s_opgFile);
}

/* Terrain projection diagnostic (VH_TERRAINPROJ_LOG, one tile/frame): RenderMapTile calls this with
 * a tile's 4 input vertices right after projection; reads back each corner from the GTE ring
 * (PC_GteProjEntry) plus H/OFX/OFY so SX-OFX = H*IR1/SZ3 is fully reconstructable. */
static FILE *s_tprojFile = NULL;

void PC_DebugTerrainProjLog(int v0x, int v0y, int v0z, int v1x, int v1y, int v1z,
                            int v2x, int v2y, int v2z, int v3x, int v3y, int v3z) {
    static int enabled = -1;
    static int lastFrame = -1;
    int c, vin[4][3];
    int ofx, ofy; int h, rt00, rt02, rt22, trx, trz;

    if (enabled < 0) enabled = (getenv("VH_TERRAINPROJ_LOG") != NULL) ? 1 : 0;
    if (!enabled) return;
    if (VSync(-1) == lastFrame) return;   /* first drawn tile of the frame only */
    lastFrame = VSync(-1);

    if (s_tprojFile == NULL) {
        s_tprojFile = fopen("vh_terrain_proj.csv", "w");
        if (s_tprojFile == NULL) return;
        fprintf(s_tprojFile, "frame,pitch,yaw,h,ofx,ofy");
        for (c = 0; c < 4; c++)
            fprintf(s_tprojFile, ",v%dx,v%dy,v%dz,sx%d,sy%d,ir1_%d,ir2_%d,ir3_%d,sz3_%d,n%d",
                    c, c, c, c, c, c, c, c, c, c);
        fprintf(s_tprojFile, "\n");
    }

    PC_GteDebugState(&ofx, &ofy, &h, &rt00, &rt02, &rt22, &trx, &trz);
    vin[0][0]=v0x; vin[0][1]=v0y; vin[0][2]=v0z;
    vin[1][0]=v1x; vin[1][1]=v1y; vin[1][2]=v1z;
    vin[2][0]=v2x; vin[2][1]=v2y; vin[2][2]=v2z;
    vin[3][0]=v3x; vin[3][1]=v3y; vin[3][2]=v3z;

    fprintf(s_tprojFile, "%d,%d,%d,%d,%d,%d", VSync(-1),
            gCameraRotation.vx, gCameraRotation.vy, h, ofx, ofy);
    for (c = 0; c < 4; c++) {
        int sx, sy, ir1, ir2, ir3, sz3, n;
        /* corners were pushed v0,v1,v2 (RTPT) then v3 (RTPS) => back = 3,2,1,0 */
        PC_GteProjEntry(3 - c, &sx, &sy, &ir1, &ir2, &ir3, &sz3, &n);
        fprintf(s_tprojFile, ",%d,%d,%d,%d,%d,%d,%d,%d,%d,%d",
                vin[c][0], vin[c][1], vin[c][2], sx, sy, ir1, ir2, ir3, sz3, n);
    }
    fprintf(s_tprojFile, "\n");
    fflush(s_tprojFile);
}

/* Full projected sprite-quad log (VH_SPRITE_QUAD_LOG): RenderUnitSprite calls this right after
 * RotTransPers4 sets the 4 quad corners, for every DRAWN unit sprite -- the corners fully reconstruct
 * the quad: a well-formed occluded crop vs a malformed quad, a corner-X-order flip. */
static FILE *s_squadFile = NULL;

void PC_DebugSpriteQuadLog(int gfx, int otz, int otIdx, int facingLeft,
                           int direction, int coords0z, int facingFront,
                           int x0, int y0, int x1, int y1, int x2, int y2, int x3, int y3,
                           int tileX, int tileZ) {
    static int enabled = -1;
    if (enabled < 0) enabled = (getenv("VH_SPRITE_QUAD_LOG") != NULL) ? 1 : 0;
    if (!enabled) return;
    if (s_squadFile == NULL) {
        s_squadFile = fopen("vh_sprite_quad.csv", "w");
        if (s_squadFile == NULL) return;
        /* pitch/yaw = gCameraRotation.vx/vy; facingLeft is driven entirely by dir = ((yaw +
         * direction + coords0z) & 0xfff) >> 10; facingLeft = !(dir==0||dir==1). Logging the three
         * raw inputs makes facingLeft reconstructable against a matched hardware pose. */
        fprintf(s_squadFile, "frame,pitch,yaw,gfx,otz,otIdx,facingLeft,direction,coords0z,facingFront,"
                            "tileX,tileZ,x0,y0,x1,y1,x2,y2,x3,y3");
        { int c; for (c = 0; c < 4; c++)
              fprintf(s_squadFile, ",ir2_%d,sz3_%d,n%d", c, c, c); }
        fprintf(s_squadFile, "\n");
    }
    fprintf(s_squadFile, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d",
            VSync(-1), gCameraRotation.vx, gCameraRotation.vy, gfx, otz, otIdx, facingLeft,
            direction, coords0z, facingFront,
            tileX, tileZ, x0, y0, x1, y1, x2, y2, x3, y3);
    /* box-quad corners went through TransformOne (RotTransPers4: v0,v1,v2 via RTPT then v3) so the
     * projection ring holds them back=3,2,1,0; dump each corner's IR2/SZ3/n to pin the ~4x Y-squish
     * (height = H*IR2/SZ3): is SZ3 4x too big, IR2 (box Y-half-extent) 4x too small, or n saturated? */
    { int c; int sx, sy, ir1, ir2, ir3, sz3, n;
      for (c = 0; c < 4; c++) {
          PC_GteProjEntry(3 - c, &sx, &sy, &ir1, &ir2, &ir3, &sz3, &n);
          fprintf(s_squadFile, ",%d,%d,%d", ir2, sz3, n);
      } }
    fprintf(s_squadFile, "\n");
    fflush(s_squadFile);
}

/* VH_FRAME_TIME=1: splits each VSync-to-VSync interval into WORK (logic + GTE + raster + present,
 * since the previous VSync return) vs IDLE (this call's pacing delay). Mean over 120 frames, tagged
 * with VSync mode + battle speed; complement of VH_RASTER_TIME / VH_PRESENT_TIME. */
static int s_ftOn = -1; static double s_ftWork, s_ftIdle; static unsigned s_ftN;
static double FtNowMs(void) {
    return (double)SDL_GetPerformanceCounter() * 1000.0 / (double)SDL_GetPerformanceFrequency();
}


/* ---- VSync-driven hooks (pc_etc_internal.h) ---------------------------------------------------- */

/* Entry of every paced VSync: close the previous frame's work/idle interval (VH_FRAME_TIME=1). */
void PC_DiagFrameEntry(int mode) {
    static double lastEntry, idleSum; static int lastMode;
    double now;
    /* Dev-only test aid: VH_DEBUG_MENU=1 turns the title screen into the retail JP debug-menu hub. See
     * docs/pc-port/subsystems/kernel.md, "Gotchas / notes". */
    {
        static int s_dbgMenu = -1;
        if (s_dbgMenu < 0) { const char *e = getenv("VH_DEBUG_MENU"); s_dbgMenu = (e && atoi(e) != 0) ? 1 : 0; }
        if (s_dbgMenu && gState.primary == STATE_TITLE_SCREEN && gState.secondary == 2 &&
            gState.state3 > 90) {
            gState.primary = STATE_LOAD_DEBUG_MENU;
            gState.secondary = 0;
        }
    }
    if (s_ftOn < 0) s_ftOn = getenv("VH_FRAME_TIME") ? 1 : 0;
    if (!s_ftOn) return;
    now = FtNowMs();
    if (lastEntry > 0) {
        s_ftWork += (now - lastEntry) - s_ftIdle;  /* everything that wasn't the pacing delay */
        idleSum  += s_ftIdle;
        if (++s_ftN >= 120) {
            double w = s_ftWork / s_ftN;
            fprintf(stderr, "[frame] mode=%d speed=%d work=%.2f idle=%.2f ms/frame "
                            "(work-only ceiling %.1f fps)\n",
                    lastMode, PC_BattleSpeedRaw(), w, idleSum / s_ftN, w > 0 ? 1000.0 / w : 0.0);
            s_ftWork = idleSum = 0; s_ftN = 0;
        }
    }
    lastEntry = now; lastMode = mode; s_ftIdle = 0;
}

/* The pacing delay itself, timed into the idle bucket when VH_FRAME_TIME is on. */
void PC_DiagIdleDelay(unsigned ms) {
    if (s_ftOn == 1) { double d0 = FtNowMs(); SDL_Delay(ms); s_ftIdle += FtNowMs() - d0; }
    else SDL_Delay(ms);
}

/* One call per paced VSync: every opt-in dense-capture CSV emits its per-tick row here. */
void PC_DiagVSyncRows(void) {
    LogCameraTraceRow();
    LogRandSeedRow();
    LogAiChainRow();
    LogCameraMatrixRow();
    LogTerrainRow();
}

/* VH_SMOKE boot harness, PadRead half: hold START through the intro movies so the port's
 * START-skip cuts them short -- the boot smoke reaches the title in ~15s instead of sitting
 * through the FMVs. Alternating press/release gives the skip logic its rising edge. */
unsigned int PC_SmokePadHold(void) {
    static int smoke = -1;
    if (smoke < 0) { const char *e = getenv("VH_SMOKE"); smoke = e && atoi(e) != 0; }
    if (smoke && gState.primary == STATE_MOVIE) {
        static unsigned t; if ((++t / 8) & 1) return PADstart;
    }
    return 0;
}

/* VH_SMOKE boot harness, VSync half: exit 0 the moment the title screen is reached, proving the
 * whole boot chain (data-segment constructors, disc mount, MDEC logo, SPU/XA init, font,
 * rasterizer) ran; exit 1 on timeout with the stuck state. Headless under SDL_VIDEODRIVER=dummy. */
void PC_SmokeFrame(void) {
    static int smoke = -1; static unsigned smokeFrames;
#ifdef __vita__
    static int firstFrame, reachedTitle;
    if (!firstFrame) {
        firstFrame = 1;
        fprintf(stderr, "Vandal Hearts Vita: first frame (state=%d)\n", (int)gState.primary);
    }
    if (!reachedTitle && gState.primary == STATE_TITLE_SCREEN) {
        reachedTitle = 1;
        fprintf(stderr, "Vandal Hearts Vita: reached title screen\n");
    }
#endif
    if (smoke < 0) { const char *e = getenv("VH_SMOKE"); smoke = e && atoi(e) != 0; }
    if (!smoke) return;
    smokeFrames++;
    if (gState.primary == STATE_TITLE_SCREEN) {
        /* VH_SMOKE_LINGER=N: keep running N more frames once the title is up, so a recording
         * run (raster_check.sh) captures the title screen actually rendering. Default 0. */
        static int linger = -1; static unsigned atTitle;
        if (linger < 0) { const char *e = getenv("VH_SMOKE_LINGER"); linger = e ? atoi(e) : 0; }
        if (atTitle == 0) atTitle = smokeFrames;
        if (smokeFrames - atTitle >= (unsigned)linger) {
            fprintf(stderr, "SMOKE: reached the title screen after %u frames -- boot chain OK\n", atTitle);
            exit(0);
        }
    }
    if (smokeFrames > 60u * 120u) {
        fprintf(stderr, "SMOKE: TIMEOUT after %u frames (primary=%d) -- boot never reached the title\n",
                smokeFrames, (int)gState.primary);
        exit(1);
    }
}

/* Per-second FPS meter -- opt-in (VH_FPS_LOG=1): a line per second is pure console noise for
 * players, and it drowns the actual signal in the logs bug reports paste. */
void PC_DiagFps(int mode) {
    static int fpsLog = -1;
    if (fpsLog < 0) { const char *e = getenv("VH_FPS_LOG"); fpsLog = e && atoi(e) != 0; }
    if (!fpsLog) return;
    s_fpsLastMode = mode;
    s_fpsWindowCalls++;
    if (s_fpsWindowStart == 0) {
        s_fpsWindowStart = SDL_GetTicks();
    } else {
        Uint32 windowElapsed = SDL_GetTicks() - s_fpsWindowStart;
        if (windowElapsed >= 1000) {
            double fps = s_fpsWindowCalls * 1000.0 / windowElapsed;
            fprintf(stderr, "[FPS] VSync() calls/sec=%.2f (mode=%d) window_ms=%u\n",
                    fps, s_fpsLastMode, windowElapsed);
            s_fpsWindowStart = SDL_GetTicks();
            s_fpsWindowCalls = 0;
        }
    }
}

/* Logs one line per gSpellsEx FX dispatch (build SPELLFX_LOG=1, enable VH_SPELLFX_LOG) to
 * vh_spellfx_log.txt and stderr; the handler NAME is resolved from the live function pointer via
 * dladdr (the port links -rdynamic). Windows and Vita log the handler index. */
#if !defined(_WIN32) && !defined(__vita__)
#include <dlfcn.h>
#endif
void PC_DiagSpellFxLog(int spellId, int slot, int objf) {
    static int enabled = -1;
    static FILE *f = NULL;
    static const char *slotNames[] = {"main", "target", "defeat"};
    extern s8 gSpellNames[72][21];
    char name[24];
    const char *sym = "?";
    int i, j;
    if (enabled < 0) enabled = (getenv("VH_SPELLFX_LOG") != NULL) ? 1 : 0;
    if (!enabled) return;
    if (f == NULL) {
        f = fopen("vh_spellfx_log.txt", "w");
        if (f == NULL) { enabled = 0; return; }
    }
    /* spell name: 21-byte fixed entries, SJIS full-width spaces (81 40) -> ASCII */
    for (i = 0, j = 0; spellId >= 0 && spellId < 72 && j < 20; i++) {
        u8 c = (u8)gSpellNames[spellId][i];
        if (c == 0) break;
        if (c == 0x81 && (u8)gSpellNames[spellId][i + 1] == 0x40) { name[j++] = ' '; i++; }
        else name[j++] = (char)c;
    }
    name[j] = '\0';
#if !defined(_WIN32) && !defined(__vita__)
    if (objf >= 0 && objf < 804 && gObjFunctionPointers[objf] != NULL) {
        Dl_info info;
        if (dladdr((void *)gObjFunctionPointers[objf], &info) && info.dli_sname != NULL)
            sym = info.dli_sname;
    }
#endif
    fprintf(f, "spell=%2d name=\"%s\" slot=%s objf=%3d handler=%s\n",
            spellId, name, (slot >= 0 && slot <= 2) ? slotNames[slot] : "?", objf, sym);
    fflush(f);
    fprintf(stderr, "[spellfx] %2d %-16s %-6s -> [%3d] %s\n",
            spellId, name, (slot >= 0 && slot <= 2) ? slotNames[slot] : "?", objf, sym);
}
