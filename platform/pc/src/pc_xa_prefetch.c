/* Speculative XA reads own a private descriptor. The foreground CD state
 * still decides when a sector is read and which sectors reach the decoder. */
#include <SDL2/SDL.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc_vita_log.h"
#include "pc_xa_prefetch.h"
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#endif

enum { XA_READ_SECTORS = 16, XA_RAW_BYTES = 2352 };
typedef struct {
    int first, count;
    unsigned char bytes[XA_READ_SECTORS][XA_RAW_BYTES];
} XaCache;
static struct {
    FILE *file;
    SDL_mutex *mutex;
    SDL_cond *cond;
    SDL_Thread *thread;
    XaCache slot[2];
    int stop, requestedLba, threadId;
    unsigned generation, requests, completed, stale, hits, misses;
    uint64_t readTicks;
} s_xaAhead;
static int s_xaExitRegistered;

static int Contains(const XaCache *slot, int lba) {
    return lba >= slot->first && lba - slot->first < slot->count;
}

static int XaPrefetchWorker(void *unused) {
    (void)unused;
    unsigned seen = 0;
    SDL_LockMutex(s_xaAhead.mutex);
#ifdef __vita__
    s_xaAhead.threadId = sceKernelGetThreadId();
#endif
    while (!s_xaAhead.stop) {
        while (!s_xaAhead.stop && s_xaAhead.generation == seen)
            SDL_CondWait(s_xaAhead.cond, s_xaAhead.mutex);
        if (s_xaAhead.stop) break;
        seen = s_xaAhead.generation;
        int lba = s_xaAhead.requestedLba;
        XaCache *slot = &s_xaAhead.slot[seen & 1];
        /* A slot is never visible to the foreground while being filled. */
        slot->count = 0;
        SDL_UnlockMutex(s_xaAhead.mutex);
        uint64_t start = SDL_GetPerformanceCounter();
        clearerr(s_xaAhead.file);
        int n = fseek(s_xaAhead.file, (long)lba * XA_RAW_BYTES, SEEK_SET) == 0
            ? (int)fread(slot->bytes, XA_RAW_BYTES, XA_READ_SECTORS, s_xaAhead.file) : 0;
        uint64_t spent = SDL_GetPerformanceCounter() - start;
        SDL_LockMutex(s_xaAhead.mutex);
        s_xaAhead.readTicks += spent;
        if (seen == s_xaAhead.generation && !s_xaAhead.stop) {
            slot->first = lba;
            slot->count = n;
            s_xaAhead.completed++;
        } else s_xaAhead.stale++;
    }
    SDL_UnlockMutex(s_xaAhead.mutex);
    return 0;
}

static void StopPrefetch(void) {
    if (s_xaAhead.thread) {
        SDL_LockMutex(s_xaAhead.mutex);
        s_xaAhead.stop = 1;
        SDL_CondSignal(s_xaAhead.cond);
        SDL_UnlockMutex(s_xaAhead.mutex);
        SDL_WaitThread(s_xaAhead.thread, NULL);
    }
    if (s_xaAhead.file) fclose(s_xaAhead.file);
    if (s_xaAhead.cond) SDL_DestroyCond(s_xaAhead.cond);
    if (s_xaAhead.mutex) SDL_DestroyMutex(s_xaAhead.mutex);
    memset(&s_xaAhead, 0, sizeof(s_xaAhead));
}

void PC_XaPrefetchMount(const char *path) {
    StopPrefetch();
    const char *setting = getenv("VH_XA_PREFETCH"), *threads = getenv("VH_THREADS");
    if (!path || !setting || strcmp(setting, "1") || (threads && strcmp(threads, "3") && strcmp(threads, "4")))
        return;
    s_xaAhead.requestedLba = -1;
    s_xaAhead.file = fopen(path, "rb");
    s_xaAhead.mutex = SDL_CreateMutex();
    s_xaAhead.cond = SDL_CreateCond();
    if (s_xaAhead.file && s_xaAhead.mutex && s_xaAhead.cond)
        s_xaAhead.thread = SDL_CreateThread(XaPrefetchWorker, "VH XA read-ahead", NULL);
    if (s_xaAhead.thread && !s_xaExitRegistered && atexit(StopPrefetch) == 0)
        s_xaExitRegistered = 1;
    if (!s_xaAhead.thread || !s_xaExitRegistered) {
        StopPrefetch();
        PC_LOG("[xa-prefetch] unavailable; foreground disc reads retained\n");
    } else PC_LOG("[xa-prefetch] enabled, two windows of %d raw sectors\n", XA_READ_SECTORS);
}

void PC_XaPrefetchHint(int lba) {
    if (!s_xaAhead.thread || lba < 0 || lba > INT_MAX / XA_RAW_BYTES - XA_READ_SECTORS) return;
    SDL_LockMutex(s_xaAhead.mutex);
    int next = lba;
    for (unsigned i = 0; i < 2; i++)
        if (Contains(&s_xaAhead.slot[i], lba)) {
            int end = s_xaAhead.slot[i].first + s_xaAhead.slot[i].count;
            next = end - lba <= 4 ? end : -1;
        }
    if (next >= 0 && !Contains(&s_xaAhead.slot[0], next) && !Contains(&s_xaAhead.slot[1], next) &&
        (s_xaAhead.requestedLba < 0 || next < s_xaAhead.requestedLba ||
         next - s_xaAhead.requestedLba >= XA_READ_SECTORS)) {
        s_xaAhead.requestedLba = next;
        s_xaAhead.generation++;
        s_xaAhead.requests++;
        SDL_CondSignal(s_xaAhead.cond);
    }
    SDL_UnlockMutex(s_xaAhead.mutex);
}

int PC_XaPrefetchCopy(int lba, void *sector) {
    if (!s_xaAhead.thread) return 0;
    SDL_LockMutex(s_xaAhead.mutex);
    int hit = 0;
    for (unsigned i = 0; i < 2; i++)
        if (Contains(&s_xaAhead.slot[i], lba)) {
            memcpy(sector, s_xaAhead.slot[i].bytes[lba - s_xaAhead.slot[i].first], XA_RAW_BYTES);
            hit = 1;
            break;
        }
    s_xaAhead.hits += hit;
    s_xaAhead.misses += !hit;
    SDL_UnlockMutex(s_xaAhead.mutex);
    return hit;
}

void PC_XaPrefetchReport(void) {
    if (!s_xaAhead.thread) return;
    SDL_LockMutex(s_xaAhead.mutex);
    unsigned hit = s_xaAhead.hits, miss = s_xaAhead.misses, requests = s_xaAhead.requests;
    unsigned completed = s_xaAhead.completed, stale = s_xaAhead.stale;
    int threadId = s_xaAhead.threadId;
    uint64_t ticks = s_xaAhead.readTicks;
    s_xaAhead.hits = s_xaAhead.misses = s_xaAhead.requests = s_xaAhead.completed = s_xaAhead.stale = 0;
    s_xaAhead.readTicks = 0;
    SDL_UnlockMutex(s_xaAhead.mutex);
    int core = -1, mask = 0;
#ifdef __vita__
    SceKernelThreadInfo info = {.size = sizeof(info)};
    if (threadId > 0 && !sceKernelGetThreadInfo(threadId, &info)) {
        core = info.lastExecutedCpuId;
        mask = info.currentCpuAffinityMask;
    }
#endif
    PC_LOG("[xa-prefetch] hit=%u miss=%u requests=%u completed=%u stale=%u workerReadMs=%.2f "
           "thread=%d lastCore=%d mask=0x%x\n",
           hit, miss, requests, completed, stale, 1000.0 * ticks / SDL_GetPerformanceFrequency(),
           threadId, core, mask);
}
