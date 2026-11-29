#ifndef VH_PC_SPU_ASYNC_H
#define VH_PC_SPU_ASYNC_H

#ifdef VH_SPU_ASYNC
#ifdef VH_MULTICORE_V2
int PC_SpuBatchRequested(void);
void PC_SpuRefillFence(void);
void PC_SpuFenceSequencer(void);
void PC_SpuPollRefill(void);
#endif
void PC_SpuAsyncPoll(void);
void PC_SpuAsyncShutdown(void);
void PC_MulticorePresented(void);
void PC_MulticoreReport(unsigned frames, double frameMs, double gpuWaitMs, double limiterMs);
const char *PC_MulticoreOverlay(unsigned row);
#endif

#endif
