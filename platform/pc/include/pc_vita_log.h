#ifndef VH_PC_VITA_LOG_H
#define VH_PC_VITA_LOG_H

#include <stdio.h>
#include <stdint.h>

#ifdef __vita__
#define PC_VITA_LOG_PATH "ux0:data/vandalhearts/" VH_PACKAGE_NAME ".log"
typedef struct {
    uint64_t open, write, close;
    unsigned flushes;
    uint64_t format, enqueue;
    uint32_t asyncIo;
    unsigned records;
} PcVitaLogStats;
void PC_VitaLogStartAsync(void);
void PC_VitaLogStopAsync(void);
void PC_VitaLogBeginBatch(void);
void PC_VitaLogEndBatch(void);
PcVitaLogStats PC_VitaLogStats(void);
#ifdef VH_SPU_ASYNC
int PC_VitaLogThreadId(void);
#endif
void PC_VitaLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
#define PC_LOG(...) PC_VitaLog(__VA_ARGS__)
#else
#define PC_LOG(...) fprintf(stderr, __VA_ARGS__)
#endif

#endif
