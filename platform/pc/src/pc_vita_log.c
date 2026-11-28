#include "pc_vita_log.h"
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <stdarg.h>
#include <SDL2/SDL.h>
#include <string.h>

/* Main-thread logging. A tick's complete records share a single open/write/
 * close cycle. Closed batches survive a process abort. */
static char batch[16384];
static size_t batchUsed;
static int batchActive;
static PcVitaLogStats stats;

enum { LOG_QUEUE = 16, LOG_CHUNK = sizeof(batch) };
static struct { size_t size; char data[LOG_CHUNK]; } queue[LOG_QUEUE];
static SDL_atomic_t produced, consumed, stopping;
static SDL_sem *ready;
static SDL_Thread *writer;
static unsigned dropped, writtenBatches, writeErrors;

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
    unsigned tail = 0;
    for (;;) {
        SDL_SemWait(ready);
        unsigned head = (unsigned)SDL_AtomicGet(&produced);
        if (tail == head && SDL_AtomicGet(&stopping)) break;
        if (tail == head) continue;
        SceUID fd = sceIoOpen(PC_VITA_LOG_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
        while (tail != head) {
            unsigned i = tail % LOG_QUEUE;
            if (fd < 0 || !WriteAll(fd, queue[i].data, queue[i].size)) writeErrors++;
            else writtenBatches++;
            SDL_AtomicSet(&consumed, (int)++tail);
        }
        if (fd >= 0 && sceIoClose(fd) < 0) writeErrors++;
        if (SDL_AtomicGet(&stopping) && tail == (unsigned)SDL_AtomicGet(&produced)) break;
    }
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
        unsigned head = (unsigned)SDL_AtomicGet(&produced);
        unsigned tail = (unsigned)SDL_AtomicGet(&consumed);
        if (head - tail >= LOG_QUEUE) { dropped++; return; }
        unsigned slot = head % LOG_QUEUE;
        memcpy(queue[slot].data, records, length);
        queue[slot].size = length;
        SDL_AtomicSet(&produced, (int)(head + 1));
        SDL_SemPost(ready);
        return;
    }
    uint64_t start = sceKernelGetProcessTimeWide();
    SceUID fd = sceIoOpen(PC_VITA_LOG_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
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

PcVitaLogStats PC_VitaLogStats(void) { return stats; }

void PC_VitaLog(const char *format, ...) {
    static char record[8192];
    static size_t used;
    va_list args;
    va_start(args, format);
    int length = vsnprintf(record + used, sizeof(record) - used, format, args);
    va_end(args);
    if (length < 0) return;
    if ((size_t)length >= sizeof(record) - used) {
        static const char end[] = " [truncated]\n";
        used = sizeof(record) - 1;
        memcpy(record + used - sizeof(end) + 1, end, sizeof(end));
    } else {
        used += length;
    }
    if (!used || record[used - 1] != '\n') return;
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
