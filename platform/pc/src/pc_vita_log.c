#include "pc_vita_log.h"
#include "pc_profile.h"
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#ifdef VH_SPU_ASYNC
#include <psp2/kernel/threadmgr.h>
#endif
#include <stdarg.h>
#include <SDL2/SDL.h>
#include <string.h>
#ifdef VH_VITA_RELEASE
#include "pc_release_settings.h"
#include <psp2/io/stat.h>
#endif

/* Main-thread logging. A tick's complete records share a single open/write/
 * close cycle. Closed batches survive a process abort. */
static char batch[16384];
static size_t batchUsed;
static int batchActive;
static PcVitaLogStats stats;

enum { LOG_QUEUE = 16, LOG_CHUNK = sizeof(batch) };
static struct { size_t size; char data[LOG_CHUNK]; } queue[LOG_QUEUE];
static SDL_atomic_t produced, consumed, stopping;
static SDL_atomic_t asyncIo;
static SDL_sem *ready;
static SDL_Thread *writer;
static unsigned dropped, writtenBatches, writeErrors;
static SceUID OpenLog(void) {
#ifdef VH_VITA_RELEASE
    SceIoStat info;
    if (sceIoGetstat(PC_VITA_LOG_PATH, &info) >= 0 && info.st_size >= 1024 * 1024) {
        const char *previous = PC_VITA_LOG_PATH ".previous";
        sceIoRemove(previous);
        if (sceIoRename(PC_VITA_LOG_PATH, previous) < 0) return -1;
    }
#endif
    return sceIoOpen(PC_VITA_LOG_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
}
#ifdef VH_SPU_ASYNC
static SDL_atomic_t writerThreadId;
int PC_VitaLogThreadId(void) { return SDL_AtomicGet(&writerThreadId); }
#endif

static int WriteAll(SceUID fd, const char *data, size_t size) {
    while (size) {
        int n = sceIoWrite(fd, data, size);
        if (n <= 0) return 0;
        data += n;
        size -= n;
    }
    return 1;
}

static int SDLCALL LogWriter(void *unused) {
    (void)unused;
#ifdef VH_SPU_ASYNC
    SDL_AtomicSet(&writerThreadId, sceKernelGetThreadId());
#endif
    unsigned tail = 0;
    for (;;) {
        SDL_SemWait(ready);
        unsigned head = (unsigned)SDL_AtomicGet(&produced);
        if (tail == head && SDL_AtomicGet(&stopping)) break;
        if (tail == head) continue;
        uint64_t ioStart = sceKernelGetProcessTimeWide();
        SceUID fd = OpenLog();
        while (tail != head) {
            unsigned i = tail % LOG_QUEUE;
            if (fd < 0 || !WriteAll(fd, queue[i].data, queue[i].size)) writeErrors++;
            else writtenBatches++;
            SDL_AtomicSet(&consumed, (int)++tail);
        }
        if (fd >= 0 && sceIoClose(fd) < 0) writeErrors++;
        SDL_AtomicAdd(&asyncIo, (int)(sceKernelGetProcessTimeWide() - ioStart));
        if (SDL_AtomicGet(&stopping) && tail == (unsigned)SDL_AtomicGet(&produced)) break;
    }
#ifdef VH_SPU_ASYNC
    SDL_AtomicSet(&writerThreadId, 0);
#endif
    return 0;
}

void PC_VitaLogStartAsync(void) {
    if (writer) return;
    ready = SDL_CreateSemaphore(0);
    if (!ready) return;
    writer = SDL_CreateThread(LogWriter, "VH log writer", NULL);
    if (!writer) { SDL_DestroySemaphore(ready); ready = NULL; return; }
    PC_LOG("[logger] asynchronous queue=%u slots\n", LOG_QUEUE);
}

void PC_VitaLogStopAsync(void) {
    if (!writer) return;
    SDL_AtomicSet(&stopping, 1);
    SDL_SemPost(ready);
    SDL_WaitThread(writer, NULL);
    SDL_DestroySemaphore(ready);
    writer = NULL;
    ready = NULL;
    PC_LOG("[logger] drained=%u dropped=%u errors=%u\n", writtenBatches, dropped, writeErrors);
}

static void WriteRecords(const char *records, size_t length) {
    if (writer) {
        uint64_t start = PC_PROFILE_START();
        unsigned head = (unsigned)SDL_AtomicGet(&produced);
        unsigned tail = (unsigned)SDL_AtomicGet(&consumed);
        if (head - tail >= LOG_QUEUE) { dropped++; return; }
        unsigned slot = head % LOG_QUEUE;
        memcpy(queue[slot].data, records, length);
        queue[slot].size = length;
        SDL_AtomicSet(&produced, (int)(head + 1));
        SDL_SemPost(ready);
        if (start) stats.enqueue += sceKernelGetProcessTimeWide() - start;
        return;
    }
    uint64_t start = sceKernelGetProcessTimeWide();
    SceUID fd = OpenLog();
    uint64_t opened = sceKernelGetProcessTimeWide();
    stats.open += opened - start;
    if (fd >= 0) {
        WriteAll(fd, records, length);
        uint64_t wrote = sceKernelGetProcessTimeWide();
        stats.write += wrote - opened;
        sceIoClose(fd);
        stats.close += sceKernelGetProcessTimeWide() - wrote;
    } else {
        fwrite(records, 1, length, stderr);
        stats.write += sceKernelGetProcessTimeWide() - opened;
    }
    stats.flushes++;
}

void PC_VitaLogBeginBatch(void) { batchActive = 1; }

void PC_VitaLogEndBatch(void) {
    if (batchUsed) WriteRecords(batch, batchUsed);
    batchUsed = 0;
    batchActive = 0;
}

PcVitaLogStats PC_VitaLogStats(void) {
    PcVitaLogStats snapshot = stats;
    snapshot.asyncIo = (uint32_t)SDL_AtomicGet(&asyncIo);
    return snapshot;
}

void PC_VitaLog(const char *format, ...) {
#ifdef VH_VITA_RC2
    /* Diagnostic summaries are infrequent. Commit each independently of
     * the frame batch and the background writer so suspend/exit cannot
     * leave a log containing only synchronous startup records. */
    if (!strncmp(format, "[fps-", 5)) {
        char line[1024];
        va_list args;
        va_start(args, format);
        int length = vsnprintf(line, sizeof(line), format, args);
        va_end(args);
        if (length <= 0) return;
        size_t size = length < (int)sizeof(line) ? (size_t)length : sizeof(line) - 1;
        line[size - 1] = '\n';
        SceUID fd = sceIoOpen(PC_VITA_LOG_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
        if (fd >= 0) {
            WriteAll(fd, line, size);
            sceIoClose(fd);
        } else fwrite(line, 1, size, stderr);
        stats.records++;
        return;
    }
#endif
    static char record[8192];
    static size_t used;
    uint64_t start = PC_PROFILE_START();
    va_list args;
    va_start(args, format);
    int length = vsnprintf(record + used, sizeof(record) - used, format, args);
    va_end(args);
    if (start) stats.format += sceKernelGetProcessTimeWide() - start;
    if (length < 0) return;
    if ((size_t)length >= sizeof(record) - used) {
        static const char end[] = " [truncated]\n";
        used = sizeof(record) - 1;
        memcpy(record + used - sizeof(end) + 1, end, sizeof(end));
    } else {
        used += length;
    }
    if (!used || record[used - 1] != '\n') return;
#ifdef VH_VITA_RELEASE
    if (!g_vhReleaseVerbose &&
        strncmp(record, "[boot]", 6) && strncmp(record, "\n[boot]", 7) &&
        strncmp(record, "[power]", 7) &&
        strncmp(record, "\n*** ", 5) &&
        strncmp(record, "PC_Config:", 10) && strncmp(record, "PC_Bootstrap:", 13) &&
        !strstr(record, " failed") && !strstr(record, " error") &&
        !strstr(record, "fallback=MDEC") &&
        strncmp(record, "[fmv] decoder=AVPlayer", 22) &&
#ifdef VH_VITA_60FPS
        strncmp(record, "[fps-", 5) &&
#endif
        strncmp(record, "[FPS]", 5)) {
        used = 0;
        return;
    }
#endif
    stats.records++;
#if defined(VH_VITA_RC1) && !defined(VH_VITA_RC2)
    /* Periodic diagnostics must reach the async writer even when profiling
     * is off or the game is paused outside the normal frame batch. */
    if (!strncmp(record, "[fps-", 5)) {
        WriteRecords(record, used);
        used = 0;
        return;
    }
#endif
    if (batchActive) {
        if (used > sizeof(batch) - batchUsed) {
            WriteRecords(batch, batchUsed);
            batchUsed = 0;
        }
        memcpy(batch + batchUsed, record, used);
        batchUsed += used;
    } else {
        WriteRecords(record, used);
    }
    used = 0;
}
