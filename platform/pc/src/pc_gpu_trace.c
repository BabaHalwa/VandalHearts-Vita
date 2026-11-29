/* pc_gpu_trace.c -- GPU trace record (VH_GPU_RECORD) / replay (VH_GPU_REPLAY) for the regression
 * harness: every rasterizer-state mutation is serialized in call order and replayed through the real
 * entry points; the FNV hash of VRAM after each frame is the signature. See tools/regress/README.md. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdint.h>
#include <limits.h>
#if defined(__vita__) && defined(VH_VITA_DIAGNOSTICS)
#include <SDL2/SDL.h>
#include <psp2/power.h>
#include "pc_profile.h"
#include "pc_vita_gpu.h"
#include "pc_bench_pixels.h"
#endif

#include "PsyQ/libgpu.h"
#include "pc_platform.h"
#include "pc_gpu_internal.h"
#include "pc_vita_log.h"

static FILE *s_trcF; static int s_trcState = -1;   /* -1 unchecked, 0 off, 1 recording, 2 done */
static unsigned s_trcFrames, s_trcMaxFrames;
static int s_trcReplaying;
static char s_benchMode;
int TrcBenchActive(void) { return s_benchMode != 0; }
int TrcHardwareReplay(void) { return s_benchMode >= 'A' && s_benchMode <= 'D'; }
int TrcFastTargets(void) { return s_benchMode == 'C' || s_benchMode == 'D'; }
int TrcPatchPolicy(void) { return s_benchMode == 'B' ? 1 : s_benchMode == 'D' ? 2 : 0; }
int TrcRecordingGxm(void) {
    const char *setting = getenv("VH_GPU_RECORD_GXM");
    return setting && !strcmp(setting, "1");
}
int TrcRecording(void) { return s_trcState == 1; }

static u32 TrcPrimSize(int type) {
    switch (type) {
    case PC_GPU_PRIM_POLY_F4:  return (u32)sizeof(POLY_F4);
    case PC_GPU_PRIM_POLY_FT4: return (u32)sizeof(POLY_FT4);
    case PC_GPU_PRIM_SPRT:     return (u32)sizeof(SPRT);
    case PC_GPU_PRIM_TILE:     return (u32)sizeof(TILE);
    case PC_GPU_PRIM_DR_MODE:  return (u32)sizeof(DR_MODE);
    default: return 0;                     /* unknown = the walker skips it too */
    }
}
/* Record layout: "VHT1", then <op:1><na:4><a><nb:4><b> records. Ops: L LoadImage(RECT, pixels),
 * M MoveImage(RECT, xy), C ClearImage(RECT, rgb), E PutDrawEnv(DRAWENV), P walked primitive (type,
 * raw struct bytes -- DR_MODE included, so mode changes replay in order), Z DrawOTag end. */
void TrcWrite(char op, const void *a, u32 na, const void *b, u32 nb) {
    if (s_trcState != 1) return;
    fputc(op, s_trcF);
    fwrite(&na, 4, 1, s_trcF); if (na) fwrite(a, 1, na, s_trcF);
    fwrite(&nb, 4, 1, s_trcF); if (nb) fwrite(b, 1, nb, s_trcF);
}
/* One walked primitive, raw struct bytes in walk order (state check + size lookup included so the
 * walker's call site stays a single line). */
void TrcPrim(int type, const void *prim) {
    if (s_trcState != 1) return;
    { u32 psz = TrcPrimSize(type);
      if (psz) { u32 t32 = (u32)type; TrcWrite('P', &t32, 4, prim, psz); } }
}
/* VH_GPU_RECORD_BATTLE=1: hold recording until the game is in an active battle (libetc's VSync arms
 * this from the battle-state dispatch each tick), so a 600-frame budget is pure battle content
 * instead of being eaten by the boot/menu lead-in. */
static int s_trcArmed;
void PC_GpuTraceArmBattle(int on) { s_trcArmed = on; }

void TrcInit(void) {
    const char *p, *n;
    if (s_trcState >= 0) return;
    if (s_trcReplaying) { s_trcState = 0; return; }
    p = getenv("VH_GPU_RECORD"); if (!p || !*p) { s_trcState = 0; return; }
    if (getenv("VH_GPU_RECORD_BATTLE") && !s_trcArmed) return;   /* stay unchecked; retry next frame */
    s_trcF = fopen(p, "wb");
    if (!s_trcF) { PC_LOG("[trace] cannot open '%s' for recording\n", p); return; }
    fwrite("VHT1", 1, 4, s_trcF);
    n = getenv("VH_GPU_RECORD_FRAMES");
    s_trcMaxFrames = (n && atoi(n) > 0) ? (unsigned)atoi(n) : 400;
    s_trcState = 1;
    PC_LOG("[trace] recording GPU trace -> %s (%u DrawOTag frames)\n", p, s_trcMaxFrames);
}
void TrcFrameEnd(void) {
    if (s_trcState != 1) return;
    TrcWrite('Z', NULL, 0, NULL, 0);
    if (++s_trcFrames >= s_trcMaxFrames) {
        fclose(s_trcF); s_trcF = NULL; s_trcState = 2;
        PC_LOG("[trace] recording complete (%u frames)\n", s_trcFrames);
    }
}
int TrcReplaying(void) { return s_trcReplaying; }

static unsigned long long HashBytes(const void *bytes, size_t n) {
    const unsigned char *b = bytes;
    unsigned long long h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}

static unsigned long long TrcVramHash(void) {
    size_t n;
    const void *bytes = PC_GpuVramBytes(&n);
    return HashBytes(bytes, n);
}

static unsigned long long TrcHiresHash(void) {   /* verification only: 16x the data at scale 4 */
    size_t n, i; unsigned long long h = 1469598103934665603ull;
    const unsigned char *b = (const unsigned char *)PC_GpuHiresBytes(&n);
    if (!b) return 0;
    for (i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}


static int SnapshotRequested(const char *list, unsigned frame) {
    while (list && *list) {
        char *end;
        unsigned long value = strtoul(list, &end, 10);
        if (end == list) break;
        if (value == frame) return 1;
        list = *end == ',' ? end + 1 : NULL;
    }
    return 0;
}

static int Snapshot(const RECT *rect, const char *dir, unsigned frame) {
    if (!dir || rect->w <= 0 || rect->h <= 0 || rect->x < 0 || rect->y < 0 ||
        rect->x + rect->w > PC_GPU_VRAM_W || rect->y + rect->h > PC_GPU_VRAM_H) return 0;
    char path[1024];
    int len = snprintf(path, sizeof(path), "%s/draw-%04u.ppm", dir, frame);
    if (len < 0 || len >= (int)sizeof(path)) return 0;
    FILE *out = fopen(path, "wb");
    if (!out) return 0;
    size_t n;
    const unsigned short *pixels = PC_GpuVramBytes(&n);
    unsigned char rgb[PC_GPU_VRAM_W * 3];
    int ok = fprintf(out, "P6\n%d %d\n255\n", rect->w, rect->h) > 0;
    for (int y = 0; ok && y < rect->h; y++) {
        for (int x = 0; x < rect->w; x++) {
            unsigned c = pixels[(rect->y + y) * PC_GPU_VRAM_W + rect->x + x];
            for (unsigned i = 0; i < 3; i++) {
                unsigned v = (c >> (5 * i)) & 31;
                rgb[3*x+i] = (v << 3) | (v >> 2);
            }
        }
        ok = fwrite(rgb, 3, rect->w, out) == (size_t)rect->w;
    }
    return fclose(out) == 0 && ok;
}

static int SnapshotVram(const char *dir, unsigned frame) {
    char path[1024];
    int len = snprintf(path, sizeof(path), "%s/draw-%04u.vram", dir, frame);
    if (len < 0 || len >= (int)sizeof(path)) return 0;
    FILE *out = fopen(path, "wb");
    if (!out) return 0;
    size_t size;
    const void *bytes = PC_GpuVramBytes(&size);
    int ok = fwrite(bytes, 1, size, out) == size;
    return fclose(out) == 0 && ok;
}

static int ValidateRecord(int op, u32 na, u32 nb, const void *a, const unsigned char *payload) {
    switch (op) {
    case 'L': {
        RECT r;
        if (na != sizeof(r)) return 0;
        memcpy(&r, a, sizeof(r));
        return r.w > 0 && r.h > 0 && nb == 2u * r.w * r.h;
    }
    case 'M': return na == sizeof(RECT) && nb == 2 * sizeof(int);
    case 'C': return na == sizeof(RECT) && nb == 3;
    case 'E': return !na && nb == sizeof(DRAWENV);
    case 'T': return na == sizeof(u32) && !nb;
    case 'Z': return !na && !nb;
    case 'P': {
        u32 type;
        if (na != sizeof(type)) return 0;
        memcpy(&type, a, sizeof(type));
        return nb && nb == TrcPrimSize(type) && nb >= 8 &&
               PC_GPU_PRIM_TYPE((const P_TAG *)payload) == type;
    }
    default: return 0;
    }
}

typedef union {
    uint64_t alignment;
    unsigned char raw[sizeof(POLY_FT4)];
} ReplayPacket;

#if defined(__vita__) && defined(VH_VITA_DIAGNOSTICS)
typedef struct {
    int arm, bus, gpu, xbar;
} ReplayClocks;

static ReplayClocks ReadClocks(void) {
    return (ReplayClocks){scePowerGetArmClockFrequency(), scePowerGetBusClockFrequency(),
        scePowerGetGpuClockFrequency(), scePowerGetGpuXbarClockFrequency()};
}

static int CompareTime(const void *a, const void *b) {
    uint64_t l = *(const uint64_t *)a, r = *(const uint64_t *)b;
    return (l > r) - (l < r);
}

enum { SMOKE_FIRST = 1917, SMOKE_LAST = 1924, SMOKE_TICK = 1857 };
/* Full VRAM hash from software replay of the recovered Vita capture at SMOKE_LAST. */
#define SMOKE_REFERENCE 0x74835a0375289280ull

#define SMOKE_WARMUP_REFERENCE 0x273995e2c1a575b4ull
#define SMOKE_DATA "ux0:data/vandalhearts/"

typedef struct {
    unsigned tick;
    unsigned long long hash;
} SmokeReference;

typedef struct {
    BenchPixelSnapshot *snapshot, *afterPresent;
    FILE *dump;
    SmokeReference reference[SMOKE_LAST + 1];
    unsigned firstMismatch, firstMeasuredMismatch, firstPresentationChange, probes, measured;
    unsigned long long finalSnapshotHash;
} SmokeScan;

static int SmokeOpen(SmokeScan *scan) {
    const char *reference = SMOKE_DATA "software-reference.csv";
    FILE *file = fopen(reference, "r");
    if (!file) {
        PC_LOG("[bench-pixels] copy %s to the Vita\n", reference);
        return 0;
    }
    char line[96];
    int ok = fgets(line, sizeof(line), file) && !strncmp(line, "draw,tick,vram", 14);
    for (unsigned i = 1; ok && i <= SMOKE_LAST; ++i) {
        SmokeReference *row = &scan->reference[i];
        unsigned draw;
        char extra;
        ok = fgets(line, sizeof(line), file) &&
             sscanf(line, "%u,%u,%16llx %c", &draw, &row->tick, &row->hash, &extra) == 3 && draw == i;
    }
    fclose(file);
    if (!ok || scan->reference[SMOKE_FIRST - 1].tick != SMOKE_TICK - 8 ||
        scan->reference[SMOKE_FIRST - 1].hash != SMOKE_WARMUP_REFERENCE ||
        scan->reference[SMOKE_LAST].tick != SMOKE_TICK ||
        scan->reference[SMOKE_LAST].hash != SMOKE_REFERENCE) {
        PC_LOG("[bench-pixels] reference CSV is invalid or does not match the recovered capture\n");
        return 0;
    }
    scan->snapshot = malloc(sizeof(*scan->snapshot));
    if (!scan->snapshot) return 0;
    scan->dump = fopen(SMOKE_DATA "benchmark-pixels.vhp", "wb");
    return scan->dump && fwrite("VHP1", 1, 4, scan->dump) == 4;
}

static int SmokeWrite(const SmokeScan *scan, const BenchPixelSnapshot *pixels,
                      unsigned draw, unsigned tick, unsigned after) {
    const uint32_t metadata[] = {draw, tick, after};
    return fwrite(metadata, sizeof(*metadata), 3, scan->dump) == 3 &&
           fwrite(pixels->page, sizeof(pixels->page), 1, scan->dump) == 1 &&
           fwrite(pixels->shadow, sizeof(pixels->shadow), 1, scan->dump) == 1 &&
           fwrite(pixels->native, sizeof(pixels->native), 1, scan->dump) == 1 &&
           fwrite(pixels->abgr, sizeof(pixels->abgr), 1, scan->dump) == 1 && fflush(scan->dump) == 0;
}

/* After localizing the first mismatch, skip the rest of early warmup.
 * Always probe 1916..1924. Neither probe resolves live VRAM in place. */
static int SmokeNeedsProbe(const SmokeScan *scan, unsigned draw) {
    return !scan->firstMismatch || draw >= SMOKE_FIRST - 1;
}

static int SmokeCollected(SmokeScan *scan, unsigned draw, unsigned tick) {
    const SmokeReference *ref = &scan->reference[draw];
    BenchPixelSnapshot *pixels = scan->snapshot;
    unsigned long long before = HashBytes(pixels->native, sizeof(pixels->native));
    unsigned changed = PC_VitaGpuBenchComparePixels(pixels);
    int firstPresentation = changed && !scan->firstPresentationChange;
    int checkpoint = draw == SMOKE_FIRST - 1 || draw == SMOKE_LAST;
    unsigned long long after = before;
    if (changed) {
        if (!scan->afterPresent) scan->afterPresent = malloc(sizeof(*scan->afterPresent));
        if (!scan->afterPresent) return 0;
        PC_VitaGpuBenchCapturePixels(scan->afterPresent);
        after = HashBytes(scan->afterPresent->native, sizeof(scan->afterPresent->native));
        if (firstPresentation) scan->firstPresentationChange = draw;
    }
    int wrongBefore = ref->tick != tick || ref->hash != before;
    int wrong = wrongBefore || ref->hash != after;
    int firstMismatch = wrong && !scan->firstMismatch;
    int firstMeasured = wrong && draw >= SMOKE_FIRST && !scan->firstMeasuredMismatch;
    if (firstMismatch || firstMeasured || firstPresentation || checkpoint) {
        if (!SmokeWrite(scan, pixels, draw, tick, 0)) return 0;
        if (changed && !SmokeWrite(scan, scan->afterPresent, draw, tick, 1)) return 0;
    }
    if (firstMeasured) scan->firstMeasuredMismatch = draw;
    if (firstMismatch) {
        scan->firstMismatch = draw;
        PC_LOG("[bench-pixels-first] draw=%u tick=%u expectedTick=%u before=%016llx after=%016llx "
               "expected=%016llx stage=%s\n",
               draw, tick, ref->tick, before, after, ref->hash, wrongBefore ? "before-present" : "after-present");
    }
    if (draw >= SMOKE_FIRST - 1 || firstPresentation) {
        PC_LOG("[bench-pixels] draw=%u tick=%u before=%016llx after=%016llx expected=%016llx "
               "presentChanged=0x%x pixels=%s\n",
               draw, tick, before, after, ref->hash, changed,
               before == ref->hash && after == ref->hash && ref->tick == tick ? "PASS" : "FAIL");
    }
    if (draw == SMOKE_LAST) scan->finalSnapshotHash = after;
    scan->probes++;
    scan->measured += draw >= SMOKE_FIRST;
    return 1;
}

static int BenchPresent(unsigned draw, unsigned first, unsigned last, const char *result) {
    char heading[48], progress[48];
    snprintf(heading, sizeof(heading), "MODE %c   PS1 BLEND %s", s_benchMode,
             s_benchMode == 'S' ? "SOFTWARE" : PC_VitaGpuBlendActive() ? "ON" : "OFF");
    if (result) snprintf(progress, sizeof(progress), "%s", result);
    else if (draw < first) snprintf(progress, sizeof(progress), "WARMUP %u / %u", draw, first - 1);
    else snprintf(progress, sizeof(progress), "MEASURED %u / %u", draw - first + 1, last - first + 1);
    PC_VitaGpuBenchPresenting(1);
    int rc = PC_GpuBenchmarkPresent(heading, progress);
    PC_VitaGpuBenchPresenting(0);
    return rc;
}

static void BenchLaunchFailure(const char *message) {
    BenchPresent(0, 1, 1, message);
    SDL_Delay(2200);
}
#endif

static unsigned ReplayIndex(const char *key, unsigned defaultValue) {
    const char *s = getenv(key);
    if (!s || !*s) return defaultValue;
    char *end;
    unsigned long v = strtoul(s, &end, 10);
    return *end || v < 1 || v > 20000 ? 0 : (unsigned)v;
}

typedef struct {
    FILE *file;
    unsigned char *preloaded;
    size_t position, size;
    int memoryOnly;
} ReplayInput;

static size_t ReadReplay(ReplayInput *input, void *dst, size_t n) {
    if (input->memoryOnly) {
        size_t available = input->size - input->position;
        if (n > available) n = available;
        memcpy(dst, input->preloaded + input->position, n);
        input->position += n;
        return n;
    }
    return fread(dst, 1, n, input->file);
}

int PC_GpuReplayTrace(const char *path) {
    enum { MAX_PAYLOAD = 2 * 1024 * 1024, BUFFER = 1024 * 1024, MAX_PACKETS = 65535 };
    FILE *f = fopen(path, "rb");
    if (!f) {
        PC_LOG("[replay] cannot open '%s'\n", path);
#if defined(__vita__) && defined(VH_VITA_DIAGNOSTICS)
        if (s_benchMode) BenchLaunchFailure("FAILED - CANNOT OPEN TRACE");
#endif
        return 2;
    }
    char *io = malloc(BUFFER);
    if (io) setvbuf(f, io, _IOFBF, BUFFER);
    char magic[4];
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "VHT1", 4)) {
        PC_LOG("[replay] '%s' is not a VHT1 GPU trace\n", path);
#if defined(__vita__) && defined(VH_VITA_DIAGNOSTICS)
        if (s_benchMode) BenchLaunchFailure("FAILED - INVALID TRACE HEADER");
#endif
        fclose(f);
        free(io);
        return 2;
    }
    s_trcReplaying = 1;
    s_trcState = 0;
    const char *verbose = getenv("VH_GPU_REPLAY_VERBOSE");
    const char *snapshots = getenv("VH_GPU_REPLAY_SNAPSHOTS");
    const char *snapshotDir = getenv("VH_GPU_REPLAY_SNAPSHOT_DIR");
    const int dumpVram = getenv("VH_GPU_REPLAY_DUMP_VRAM") != NULL;
    const int hashHires = getenv("VH_GPU_REPLAY_HASH_HIRES") != NULL;
    unsigned frame = 0, complete = 0, tick = 0, first = 1, last = UINT_MAX;
    int status = 0, pending = 0, hashRun = 1;
    const char *failure = NULL;
    double drawMs = 0;
    unsigned long long combined = 1469598103934665603ull;
    RECT clip = {0, 0, 320, 240};
    ReplayPacket *arena = NULL;
    size_t capacity = 0, count = 0, payloadCap = 0;
    unsigned char *payload = NULL;
    FILE *hashOut = NULL;
    ReplayInput input = {.file = f};

#if defined(__vita__) && defined(VH_VITA_DIAGNOSTICS)
    uint64_t *samples = NULL;
    unsigned sampleCount = 0, beginTick = 0, endTick = 0, clocksChanged = 0;
    ReplayClocks initial = ReadClocks();
    uint64_t presentUs = 0, setupUs = 0, loadBytes = 0;
    unsigned loads = 0, moves = 0, clears = 0, drawEnvs = 0;
    int smoke = 0, uvProbe = 0, uvProbeMismatch = 0;
    SmokeScan *pixelScan = NULL;
    if (s_benchMode) {
#ifdef VH_VITA_HIRES_FAST
        PC_LOG("[bench-hires] requestedScale=%d activeScale=%d\n", g_vitaGxmScale, PC_VitaGpuActiveScale());
        if (g_vitaGxmScale != PC_VitaGpuActiveScale()) {
            failure = "requested GXM resolution unavailable; see startup self-test";
            goto done;
        }
#endif
        const char *check = getenv("VH_GPU_BENCH_CHECK");
        const char *smokeSetting = getenv("VH_GPU_BENCH_SMOKE");
        smoke = smokeSetting && !strcmp(smokeSetting, "1");
        const char *probeSetting = getenv("VH_GPU_BENCH_UV_PROBE");
        uvProbe = probeSetting && !strcmp(probeSetting, "1");
        if (uvProbe && (smoke || s_benchMode != 'A')) {
            failure = "UV probe requires mode A with transformation smoke off";
            goto done;
        }
        hashRun = uvProbe || (!smoke && check && !strcmp(check, "1"));
        first = uvProbe ? 569 : smoke ? SMOKE_FIRST : ReplayIndex("VH_GPU_BENCH_FIRST", 1917);
        last = uvProbe ? 570 : smoke ? SMOKE_LAST : ReplayIndex("VH_GPU_BENCH_LAST", 2276);
        if (smoke && s_benchMode != 'A') {
            failure = "smoke requires mode A";
            goto done;
        }
        if (!first || last < first) {
            failure = "invalid draw range";
            goto done;
        }
        PC_LOG("[bench] mode=%c check=%d smoke=%d range=%u..%u CPU=%d BUS=%d GPU=%d XBAR=%d MHz file=%s\n",
               s_benchMode, hashRun, smoke, first, last, initial.arm, initial.bus, initial.gpu, initial.xbar, path);
        if (smoke) {
            pixelScan = calloc(1, sizeof(*pixelScan));
            if (!pixelScan || !SmokeOpen(pixelScan)) {
                failure = "cannot initialize pixel reference or output dump";
                goto done;
            }
        }
        if (hashRun) {
            char csv[128];
            snprintf(csv, sizeof(csv), "ux0:data/vandalhearts/benchmark-%c-hashes.csv", s_benchMode);
            hashOut = fopen(csv, "w");
            if (!hashOut) { failure = "cannot open benchmark hash CSV"; goto done; }
            fprintf(hashOut, "draw,tick,vram\n");
        } else {
            samples = malloc((last - first + 1) * sizeof(*samples));
            if (!samples) { failure = "cannot allocate timing samples"; goto done; }
        }
        if (BenchPresent(0, first, last, NULL)) {
            failure = "initial progress presentation failed";
            goto done;
        }
    }
#endif

    if (!s_benchMode) {
        last = ReplayIndex("VH_GPU_REPLAY_LAST", UINT_MAX);
        if (!last) { failure = "invalid VH_GPU_REPLAY_LAST"; goto replayCleanup; }
        const char *scale = getenv("VH_INTERNAL_SCALE");
        if (scale && atoi(scale) > 1) PC_GpuSetInternalScale(atoi(scale));
    }

    while (frame < last) {
#if defined(__vita__) && defined(VH_VITA_DIAGNOSTICS)
        if (s_benchMode && !pending) PC_VitaGpuBenchDraw(frame + 1, tick);
        if (s_benchMode && frame + 1 == first && !pending) {
            PC_VitaGpuBenchReset();
#ifdef VH_MULTICORE_V2
            PC_VitaRenderWorkerReport(0);
#endif
        }
        if (samples && frame + 1 == first && !input.memoryOnly) {
            enum { LIMIT = 16 * 1024 * 1024 };
            input.preloaded = malloc(LIMIT);
            if (!input.preloaded) { failure = "cannot allocate measured range preload"; break; }
            input.size = fread(input.preloaded, 1, LIMIT, f);
            input.memoryOnly = 1;
            PC_LOG("[bench] preloaded=%u bytes cap=%u\n", (unsigned)input.size, LIMIT);
        }
#endif
        unsigned char opcode;
        int op = ReadReplay(&input, &opcode, 1) == 1 ? opcode : EOF;
        u32 na, nb;
        union { uint64_t alignment; unsigned char raw[64]; } a;
        if (op == EOF) {
            if (pending || ferror(f) || (frame < last && last != UINT_MAX))
                failure = input.memoryOnly && input.size == 16 * 1024 * 1024 ?
                    "selected range exceeds 16 MiB preload" : "trace ended before a complete requested draw";
            break;
        }
        if (ReadReplay(&input, &na, sizeof(na)) != sizeof(na) || na > sizeof(a.raw) ||
            ReadReplay(&input, a.raw, na) != na || ReadReplay(&input, &nb, sizeof(nb)) != sizeof(nb) ||
            nb > MAX_PAYLOAD) {
            failure = "invalid or truncated record header";
            break;
        }
        if (nb > payloadCap) {
            void *larger = realloc(payload, nb);
            if (!larger) { failure = "cannot allocate replay record or packet storage"; break; }
            payload = larger;
            payloadCap = nb;
        }
        if ((nb && ReadReplay(&input, payload, nb) != nb) || !ValidateRecord(op, na, nb, a.raw, payload)) {
            failure = "invalid or truncated record payload";
            break;
        }
        pending = op != 'Z';
#if defined(__vita__) && defined(VH_VITA_DIAGNOSTICS)
        const int preparation = s_benchMode && frame + 1 >= first && strchr("LMCE", op);
        uint64_t setupStart = preparation ? PC_ProfileNow() : 0;
        if (preparation) {
            loads += op == 'L';
            moves += op == 'M';
            clears += op == 'C';
            drawEnvs += op == 'E';
            if (op == 'L') loadBytes += nb;
        }
#endif
        switch (op) {
        case 'L': LoadImage((RECT *)a.raw, (unsigned int *)payload); break;
        case 'M': {
            const int *xy = (const int *)payload;
            MoveImage((RECT *)a.raw, xy[0], xy[1]);
            break;
        }
        case 'C': ClearImage((RECT *)a.raw, payload[0], payload[1], payload[2]); break;
        case 'E': {
            DRAWENV env;
            memcpy(&env, payload, sizeof(env));
            clip = env.clip;
            PutDrawEnv(&env);
            break;
        }
        case 'T':
            memcpy(&tick, a.raw, sizeof(tick));
#if defined(__vita__) && defined(VH_VITA_DIAGNOSTICS)
            if (s_benchMode) PC_VitaGpuBenchDraw(frame + 1, tick);
#endif
            break;
        case 'P': {
            if (count == MAX_PACKETS) { failure = "too many packets in a draw"; break; }
            if (count == capacity) {
                size_t size = capacity ? capacity * 2 : 1024;
                if (size > MAX_PACKETS) size = MAX_PACKETS;
                ReplayPacket *larger = realloc(arena, size * sizeof(*arena));
                if (!larger) { failure = "cannot allocate replay record or packet storage"; break; }
                arena = larger;
                capacity = size;
            }
            memcpy(arena[count++].raw, payload, nb);
            break;
        }
        case 'Z': {
            u32 head = 0;
            PC_OtResetTokens();
            for (size_t i = count; i-- > 0;) {
                P_TAG *pr = (P_TAG *)arena[i].raw;
                pr->tag = head;
                head = PC_OtMint(pr, 0);
            }
            frame++;
#if defined(__vita__) && defined(VH_VITA_DIAGNOSTICS)
            if (s_benchMode) {
                if (frame == first) {
                    beginTick = tick;
                    initial = ReadClocks();
                    PC_LOG("[bench-clocks] measured start CPU=%d BUS=%d GPU=%d XBAR=%d MHz\n",
                           initial.arm, initial.bus, initial.gpu, initial.xbar);
                }
                PC_VitaGpuBenchDrawStart();
                uint64_t start = samples && frame >= first ? PC_ProfileNow() : 0;
                DrawOTag(&head);
                if (!PC_VitaGpuBenchFailed()) PC_VitaGpuBenchEndDraw();
                if (start && !PC_VitaGpuBenchFailed()) samples[sampleCount++] = PC_ProfileNow() - start;
                if (PC_VitaGpuBenchFailed()) break;
                if (frame >= first) {
                    endTick = tick;
                    if (smoke || (frame - first) % 60 == 0) {
                        ReplayClocks current = ReadClocks();
                        clocksChanged |= memcmp(&initial, &current, sizeof(current)) != 0;
                    }
                }
                PC_VitaGpuBenchAccumulate();
                /* Match gameplay's transient vertex pool rotation. Progress uses only the
                 * existing display target and its scene is excluded from OT accounting. */
                int probe = pixelScan && SmokeNeedsProbe(pixelScan, frame);
                if (probe) PC_VitaGpuBenchCapturePixels(pixelScan->snapshot);
                uint64_t displayStart = PC_ProfileNow();
                if (BenchPresent(frame, first, last, NULL)) failure = "progress presentation failed";
                if (frame >= first) presentUs += PC_ProfileNow() - displayStart;
                if (failure || PC_VitaGpuBenchFailed()) break;
                if (probe && !SmokeCollected(pixelScan, frame, tick)) {
                    failure = "cannot write pixel dump";
                    break;
                }
            } else
#endif
            {
#ifndef _WIN32
                struct timespec t0, t1;
                clock_gettime(CLOCK_MONOTONIC, &t0);
#endif
                DrawOTag(&head);
#ifndef _WIN32
                clock_gettime(CLOCK_MONOTONIC, &t1);
                drawMs += (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
#endif
            }
            if (hashRun && frame >= first) {
                unsigned long long fh = TrcVramHash();
#if defined(__vita__) && defined(VH_VITA_DIAGNOSTICS)
                if (uvProbe) {
                    unsigned long long expected = frame == 569 ? 0xaae786d939dedaf2ull : 0xcbd3d17ff8fd4616ull;
                    size_t size;
                    const unsigned short *pixels = PC_GpuVramBytes(&size);
                    int match = fh == expected && tick == 502;
                    PC_LOG("[bench-uv-probe] draw=%u tick=%u fullVram=%016llx expected=%016llx "
                           "pixels(124,312;120,315;116,322;116,324)=%04x,%04x,%04x,%04x result=%s\n",
                           frame, tick, fh, expected, pixels[312*PC_GPU_VRAM_W+124], pixels[315*PC_GPU_VRAM_W+120],
                           pixels[322*PC_GPU_VRAM_W+116], pixels[324*PC_GPU_VRAM_W+116], match ? "PASS" : "FAIL");
                    uvProbeMismatch |= !match;
                }
#endif
                if (hashHires) {
                    combined ^= TrcHiresHash();
                    combined *= 1099511628211ull;
                }
                combined ^= fh;
                combined *= 1099511628211ull;
                if (hashOut && fprintf(hashOut, "%u,%u,%016llx\n", frame, tick, fh) < 0)
                    status = 2;
                if (verbose)
                    fprintf(stderr, "[replay] frame %u tick=%u prims=%u vram=%016llx\n", frame, tick, (unsigned)count, fh);
                if (SnapshotRequested(snapshots, frame) &&
                    (!Snapshot(&clip, snapshotDir, frame) || (dumpVram && !SnapshotVram(snapshotDir, frame))))
                    status = 2;
            }
            count = 0;
            break;
        }
        }
#if defined(__vita__) && defined(VH_VITA_DIAGNOSTICS)
        if (setupStart) setupUs += PC_ProfileNow() - setupStart;
        if (TrcHardwareReplay() && (PC_VitaGpuBenchFailed() || !PC_VitaGpuBlendActive() || !PC_VitaGpuEnabled()))
            failure = "hardware renderer failed or was disabled";
#endif
        if (failure || status) break;
        if (op == 'Z') complete = frame;
    }

#if defined(__vita__) && defined(VH_VITA_DIAGNOSTICS)
done:
    if (s_benchMode) {
        if (hashOut) {
            if (fclose(hashOut)) status = 2;
            hashOut = NULL;
        }
        if (!failure && status) failure = "benchmark hash or snapshot output failed";
        if (!failure && uvProbeMismatch) failure = "focused UV probe full VRAM reference mismatch";
        if (!failure && complete != last) failure = "selected draw range did not complete";
        if (!failure && TrcHardwareReplay() && !PC_VitaGpuBenchHasBlendDraws() &&
            !PC_VitaGpuBenchHasDensePatches())
            failure = "measured range contains no blend submissions or dense patches";
        uint64_t drain = 0;
        if (!failure) {
            uint64_t start = PC_ProfileNow();
            PC_VitaGpuBenchDrain();
            drain = PC_ProfileNow() - start;
            ReplayClocks current = ReadClocks();
            clocksChanged |= memcmp(&initial, &current, sizeof(current)) != 0;
            if (PC_VitaGpuBenchFailed()) failure = "hardware renderer failed during final drain";
            else if (clocksChanged) failure = "clock frequencies changed during measurement";
        }
        if (complete >= first || frame >= first) {
            PC_VitaGpuBenchReport();
#ifdef VH_MULTICORE_V2
            PC_VitaRenderWorkerReport(1);
#endif
        }
        if (!failure) {
            PC_LOG("[bench-replay] loads=%u loadPayloadBytes=%llu moves=%u clears=%u drawEnvs=%u "
                   "setupUs=%llu presentUs=%llu preloadConsumed=%u/%u\n",
                   loads, (unsigned long long)loadBytes, moves, clears, drawEnvs,
                   (unsigned long long)setupUs, (unsigned long long)presentUs,
                   (unsigned)input.position, (unsigned)input.size);
        }
        if (pixelScan && pixelScan->dump) {
            if (fclose(pixelScan->dump) && !failure) failure = "cannot close pixel dump";
            pixelScan->dump = NULL;
        }
        if (!failure && smoke) {
            /* Verify the ordinary in-place readback and original golden hash as well. */
            unsigned long long actual = TrcVramHash();
            int equal = actual == SMOKE_REFERENCE && tick == SMOKE_TICK && !PC_VitaGpuBenchFailed() &&
                        actual == pixelScan->finalSnapshotHash && !pixelScan->firstMismatch &&
                        !pixelScan->firstPresentationChange && pixelScan->measured == SMOKE_LAST - SMOKE_FIRST + 1;
            PC_LOG("[bench-smoke-pixels] draw=%u tick=%u actual=%016llx expected=%016llx "
                   "snapshot=%016llx resolveMatches=%d result=%s\n",
                   frame, tick, actual, SMOKE_REFERENCE, pixelScan->finalSnapshotHash,
                   actual == pixelScan->finalSnapshotHash, equal ? "PASS" : "FAIL");
            PC_LOG("[bench-pixels-summary] probes=%u measured=%u firstMismatch=%u firstMeasuredMismatch=%u firstPresentChange=%u "
                   "capture=benchmark-pixels.vhp diagnosticWaits=outside-draw-timer\n",
                   pixelScan->probes, pixelScan->measured, pixelScan->firstMismatch,
                   pixelScan->firstMeasuredMismatch, pixelScan->firstPresentationChange);
            if (!equal) failure = "smoke reference, presentation invariance or readback mismatch";
        }
        if (!failure && sampleCount && !smoke) {
            qsort(samples, sampleCount, sizeof(*samples), CompareTime);
            PC_LOG("[bench-timing] mode=%c samples=%u ticks=%u..%u median=%llu p95=%llu p99=%llu worst=%llu drain=%llu us clocksChanged=%u\n",
                   s_benchMode, sampleCount, beginTick, endTick,
                   (unsigned long long)samples[(sampleCount * 50 + 99) / 100 - 1],
                   (unsigned long long)samples[(sampleCount * 95 + 99) / 100 - 1],
                   (unsigned long long)samples[(sampleCount * 99 + 99) / 100 - 1],
                   (unsigned long long)samples[sampleCount - 1], (unsigned long long)drain, clocksChanged);
        } else if (!failure && !smoke) {
            PC_LOG("[bench-check] mode=%c draws=%u hash=%016llx clocksChanged=%u\n",
                   s_benchMode, frame - first + 1, combined, clocksChanged);
        }
        if (failure) {
            unsigned abortDraw = frame > complete ? frame : complete + 1;
            if (pixelScan && pixelScan->firstMismatch) abortDraw = pixelScan->firstMismatch;
            else if (pixelScan && pixelScan->firstPresentationChange) abortDraw = pixelScan->firstPresentationChange;
            PC_LOG("[bench] ABORT mode=%c after=%u draw=%u phase=%s shader=%s clocksChanged=%u reason=%s\n",
                   s_benchMode, complete, abortDraw, abortDraw < first ? "warmup" : "measure",
                   PC_VitaGpuBlendActive() ? "ON" : "OFF", clocksChanged, failure);
            status = 2;
            PC_VitaGpuBenchEndDraw();
        } else {
            PC_LOG("[bench] COMPLETE mode=%c draws=%u..%u shader=%s clocksChanged=%u\n",
                   s_benchMode, first, last, s_benchMode == 'S' ? "SOFTWARE" : "ON", clocksChanged);
        }
        BenchPresent(frame, first, last, failure ? "FAILED - SEE BENCHMARK LOG" :
                     smoke ? "COMPLETE - REFERENCE PIXELS PASS" : "COMPLETE - SEE BENCHMARK LOG");
        SDL_Delay(2200);
    }
    free(samples);
    if (pixelScan) {
        free(pixelScan->afterPresent);
        free(pixelScan->snapshot);
        free(pixelScan);
    }
#endif
replayCleanup:
    if (!s_benchMode && failure) {
        PC_LOG("[replay] %s after %u complete draws\n", failure, complete);
        status = 2;
    }
    if (hashOut && fclose(hashOut)) status = 2;
    fclose(f);
    free(io);
    free(arena);
    free(payload);
    free(input.preloaded);
    if (!s_benchMode) {
        printf("REPLAY frames=%u combined=%016llx\n", frame, combined);
        if (drawMs > 0 && frame)
            fprintf(stderr, "[replay] DrawOTag total=%.0fms mean=%.2fms/draw\n", drawMs, drawMs / frame);
    }
    return status || !frame ? 2 : 0;
}

int PC_GpuBenchmark(const char *mode, const char *path) {
#if defined(__vita__) && defined(VH_VITA_DIAGNOSTICS)
    if (!mode || !mode[0] || mode[1] || !strchr("ABCDS", mode[0])) {
        PC_LOG("[bench] choose mode A, B, C, D or S\n");
        return 2;
    }
    s_benchMode = *mode;
    if (TrcHardwareReplay() && (!PC_VitaGpuEnabled() || !PC_VitaGpuBlendActive())) {
        PC_LOG("[bench] ABORT mode=%c reason=GXM and a validated blend shader are required\n", *mode);
        BenchLaunchFailure("FAILED - GXM BLEND UNAVAILABLE");
        return 2;
    }
    SDL_version sdl;
    SDL_GetVersion(&sdl);
    PC_LOG("[bench] SDL=%u.%u.%u\n", sdl.major, sdl.minor, sdl.patch);
    if (TrcHardwareReplay()) PC_VitaGpuBenchCaptureSdlLog(1);
    int status = PC_GpuReplayTrace(path);
    if (TrcHardwareReplay()) PC_VitaGpuBenchCaptureSdlLog(0);
    return status;
#else
    (void)mode;
    (void)path;
    return 2;
#endif
}
