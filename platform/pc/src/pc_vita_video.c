#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <string.h>
#include <psp2/avplayer.h>
#include <psp2/sysmodule.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/processmgr.h>
#include "pc_platform.h"
#include "pc_overlay.h"
#include "pc_vita_video.h"
#include "pc_profile.h"
#include "pc_vita_log.h"
#include "pc_xa.h"
#include "pc_fmv_clock.h"
#include "pc_avplayer_handle.h"

static SceAvPlayerHandle s_player;
static int s_playerOpen, s_activeReported;
static int s_moduleLoaded;
static int s_pending, s_presentFailed;
static SceAvPlayerFrameInfo s_frame;
static uint64_t s_openTime, s_lastTime;
static uint64_t s_lastPts, s_uploadPts, s_pollUs, s_maxPollUs, s_peakAudioDrift, s_mediaDuration;
static int64_t s_audioDrift;
static unsigned s_decoded, s_uploaded, s_presented, s_lastUploadPresented, s_late, s_ptsGaps, s_pollCount, s_audioChecks;
static unsigned s_fallback, s_lba;
static SceKernelFreeMemorySizeInfo s_memoryBefore;
static unsigned s_heapFailures, s_frameAllocated, s_frameFreed, s_frameFailures;
static unsigned s_frameRequestSize, s_frameRequestAlign;
static int s_frameError;

static void *Allocate(void *arg, uint32_t alignment, uint32_t size) {
    void *ptr = (alignment & (alignment - 1)) ? NULL :
                memalign(alignment < sizeof(void *) ? sizeof(void *) : alignment, size);
    if (!ptr) __atomic_add_fetch(&s_heapFailures, 1, __ATOMIC_RELAXED);
    return ptr;
}

static void Deallocate(void *arg, void *ptr) { free(ptr); }

static void *AllocateFrame(void *arg, uint32_t alignment, uint32_t size) {
    const uint32_t granularity = 1024 * 1024;
    void *ptr = NULL;
    int error = -1;
    __atomic_store_n(&s_frameRequestSize, size, __ATOMIC_RELAXED);
    __atomic_store_n(&s_frameRequestAlign, alignment, __ATOMIC_RELAXED);
    if (size && !(alignment & (alignment - 1)) && alignment <= granularity &&
        size <= UINT32_MAX - (granularity - 1)) {
        SceUID block = sceKernelAllocMemBlock("VHVideoFrame", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW,
                                              (size + granularity - 1) & ~(granularity - 1), NULL);
        error = block;
        if (block >= 0) {
            error = sceKernelGetMemBlockBase(block, &ptr);
            if (error >= 0 && ptr && (!alignment || !((uintptr_t)ptr & (alignment - 1)))) {
                __atomic_add_fetch(&s_frameAllocated, 1, __ATOMIC_RELAXED);
                return ptr;
            }
            if (error >= 0) error = -2; /* Invalid base or alignment. */
            sceKernelFreeMemBlock(block);
        }
    }
    __atomic_store_n(&s_frameError, error, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_frameFailures, 1, __ATOMIC_RELAXED);
    return NULL;
}

static void DeallocateFrame(void *arg, void *ptr) {
    if (ptr) {
        SceUID block = sceKernelFindMemBlockByAddr(ptr, 0);
        if (block >= 0 && sceKernelFreeMemBlock(block) >= 0)
            __atomic_add_fetch(&s_frameFreed, 1, __ATOMIC_RELAXED);
    }
}

static void ReportAllocations(const char *stage) {
    PC_LOG("[h264] lba=%x alloc stage=%s heapFailures=%u frameAllocated=%u frameFreed=%u "
           "frameFailures=%u lastFrameSize=%u lastFrameAlign=%u lastFrameError=0x%08x\n",
           s_lba, stage, __atomic_load_n(&s_heapFailures, __ATOMIC_RELAXED),
           __atomic_load_n(&s_frameAllocated, __ATOMIC_RELAXED),
           __atomic_load_n(&s_frameFreed, __ATOMIC_RELAXED),
           __atomic_load_n(&s_frameFailures, __ATOMIC_RELAXED),
           __atomic_load_n(&s_frameRequestSize, __ATOMIC_RELAXED),
           __atomic_load_n(&s_frameRequestAlign, __ATOMIC_RELAXED),
           (unsigned)__atomic_load_n(&s_frameError, __ATOMIC_RELAXED));
}

void PC_VitaVideoClose(void) {
    if (s_playerOpen) {
        uint64_t duration = sceKernelGetProcessTimeWide() - s_openTime;
        int stopped = sceAvPlayerStop(s_player);
        int closed = sceAvPlayerClose(s_player);
        PC_LOG("[h264] lba=%x stop=0x%08x close=0x%08x\n", s_lba, (unsigned)stopped, (unsigned)closed);
        ReportAllocations("close");
        SceKernelFreeMemorySizeInfo after = {.size = sizeof(after)};
        sceKernelGetFreeMemorySize(&after);
        PC_LOG("[fmv] lba=%x decoder=AVPlayer elapsedMs=%llu mediaMs=%llu delivered=%u uploaded=%u presented=%u lateDiscarded=%u ptsGaps=%u "
               "polls=%u pollUs=%llu maxPollUs=%llu lastPtsMs=%llu audioDriftMs=%lld peakAudioDriftMs=%llu "
               "audioChecks=%u xaUnderruns=%u fallback=%u freeMain=%u/%u freeCdram=%u/%u\n",
               s_lba, (unsigned long long)(duration / 1000), (unsigned long long)s_mediaDuration,
               s_decoded, s_uploaded, s_presented, s_late, s_ptsGaps,
               s_pollCount, (unsigned long long)s_pollUs, (unsigned long long)s_maxPollUs,
               (unsigned long long)s_lastPts, (long long)s_audioDrift, (unsigned long long)s_peakAudioDrift,
               s_audioChecks, PC_XaUnderruns(), s_fallback, s_memoryBefore.size_user, after.size_user,
               s_memoryBefore.size_cdram, after.size_cdram);
    }
    s_player = 0;
    s_playerOpen = 0;
    s_pending = s_presentFailed = 0;
}

void PC_VitaVideoPresented(void) {
    if (s_playerOpen && s_lastUploadPresented != s_uploaded) {
        s_lastUploadPresented = s_uploaded;
        s_presented++;
        if (s_presented == 1)
            PC_LOG("[h264] lba=%x first hardware frame presented ptsMs=%llu\n",
                   s_lba, (unsigned long long)s_uploadPts);
        int64_t audio = PC_XaMoviePositionMs();
        if (audio >= 0) {
            s_audioDrift = (int64_t)s_uploadPts - audio;
            uint64_t drift = (uint64_t)llabs(s_audioDrift);
            if (drift > s_peakAudioDrift) s_peakAudioDrift = drift;
            s_audioChecks++;
        }
    }
}

void PC_VitaVideoPresentFailed(void) { s_presentFailed = 1; }

int PC_VitaVideoOpen(int lba) {
    const char *setting = getenv("VH_VITA_H264");
    char dir[512], path[560];
    FILE *probe;
    SceAvPlayerInitData init = {0};
    int result;
    if (!setting || strcmp(setting, "1")) return 0;
    if (!PC_GetDeployDir(dir, sizeof(dir))) {
        PC_LOG("[h264] lba=%x fallback=MDEC reason=deployment directory unavailable\n", (unsigned)lba);
        return 0;
    }
    snprintf(path, sizeof(path), "%s/movies/%x.mp4", dir, lba);
    probe = fopen(path, "rb");
    if (!probe) {
        PC_LOG("[h264] replacement unavailable: %s\n", path);
        return 0;
    }
    unsigned char header[12];
    int isMp4 = fread(header, 1, sizeof(header), probe) == sizeof(header) &&
                !memcmp(header + 4, "ftyp", 4);
    fclose(probe);
    if (!isMp4) {
        PC_LOG("[h264] invalid MP4 header: %s\n", path);
        return 0;
    }
    PC_LOG("[h264] lba=%x MP4 file opened and header accepted path=%s\n", (unsigned)lba, path);

    if (!s_moduleLoaded) {
        result = sceSysmoduleLoadModule(SCE_SYSMODULE_AVPLAYER);
        PC_LOG("[h264] module=AVPLAYER load=0x%08x\n", (unsigned)result);
        if (result < 0) {
            PC_LOG( "[h264] AVPlayer module load failed: 0x%08x\n", (unsigned)result);
            return 0;
        }
        s_moduleLoaded = 1;
    } else PC_LOG("[h264] module=AVPLAYER already loaded\n");
    init.memoryReplacement.allocate = Allocate;
    init.memoryReplacement.deallocate = Deallocate;
    init.memoryReplacement.allocateTexture = AllocateFrame;
    init.memoryReplacement.deallocateTexture = DeallocateFrame;
    init.basePriority = 0xa0;
    init.numOutputVideoFrameBuffers = 3;
    init.autoStart = SCE_TRUE;
    s_memoryBefore = (SceKernelFreeMemorySizeInfo){.size = sizeof(s_memoryBefore)};
    sceKernelGetFreeMemorySize(&s_memoryBefore);
    s_openTime = s_lastTime = sceKernelGetProcessTimeWide();
    s_lba = lba;
    s_heapFailures = s_frameAllocated = s_frameFreed = s_frameFailures = 0;
    s_frameRequestSize = s_frameRequestAlign = 0;
    s_frameError = 0;
    s_activeReported = 0;
    s_pending = s_presentFailed = 0;
    s_decoded = s_uploaded = s_presented = s_lastUploadPresented = s_late = s_ptsGaps = 0;
    s_pollCount = s_audioChecks = s_fallback = 0;
    s_lastPts = s_pollUs = s_maxPollUs = s_peakAudioDrift = s_mediaDuration = 0;
    s_audioDrift = 0;
    PC_LOG("[h264] lba=%x init priority=%u buffers=%d autoStart=%u files=firmware "
           "heap=memalign frames=PHYCONT_NC gxmMapping=SDL_NV12_copy\n",
           s_lba, init.basePriority, init.numOutputVideoFrameBuffers, (unsigned)init.autoStart);
    SceAvPlayerHandle handle = sceAvPlayerInit(&init);
    ReportAllocations("init");
    if (!PC_AvPlayerHandleValid((uint32_t)handle)) {
        PC_LOG("[h264] lba=%x init=0x%08x fallback=MDEC reason=invalid AVPlayer handle\n",
               s_lba, (unsigned)handle);
        return 0;
    }
    s_player = handle;
    s_playerOpen = 1;
    PC_LOG("[h264] lba=%x AVPlayer handle accepted=0x%08x\n", s_lba, (unsigned)handle);
    result = sceAvPlayerAddSource(s_player, path);
    PC_LOG("[h264] lba=%x AddSource=0x%08x autoStart=1\n", s_lba, (unsigned)result);
    if (result < 0) {
        PC_LOG( "[h264] could not open %s: 0x%08x\n", path, (unsigned)result);
        s_fallback = 1;
        PC_VitaVideoClose();
        return 0;
    }
    s_lastTime = sceKernelGetProcessTimeWide();
    s_activeReported = sceAvPlayerIsActive(s_player) != 0;
    PC_LOG("[h264] lba=%x playback auto-start initialActive=%d\n", s_lba, s_activeReported);
    ReportAllocations("source");
    return 1;
}

static int Fallback(const char *reason, int frame) {
    s_fallback = 1;
    PC_LOG("[fmv] decoder=AVPlayer frame=%d fallback=%s\n", frame, reason);
    return 0;
}

int PC_VitaVideoStep(int frame, int subtick) {
    uint64_t now = sceKernelGetProcessTimeWide();
    uint64_t due = PC_FmvMovieTimeMs(frame, subtick);
    if (!s_playerOpen) return Fallback("player unavailable", frame);
    if (s_presentFailed) return Fallback("NV12 presentation failed", frame);
    if (PC_OverlayIsOpen()) return Fallback("options overlay opened", frame);
    if (!s_activeReported && sceAvPlayerIsActive(s_player)) {
        s_activeReported = 1;
        PC_LOG("[h264] lba=%x playback active after AddSource auto-start\n", s_lba);
    }
    /* Audio playback continues across slow game ticks. Use its source
     * offset while the queue is healthy, and preserve the original movie
     * counter as the clock for startup, silence and recovery. */
    int64_t audio = PC_XaMoviePositionMs();
    if (audio >= 0) due = (uint64_t)audio;
    /* Never retain a decoder buffer across another GetVideoData call.
     * Keep one early frame pending; drop late frames with a bounded drain. */
    for (unsigned i = 0; i < 4; ++i) {
        if (!s_pending) {
            PcProfileTime start = PC_PROFILE_START();
            uint64_t poll = sceKernelGetProcessTimeWide();
            s_pending = sceAvPlayerGetVideoData(s_player, &s_frame);
            uint64_t cost = sceKernelGetProcessTimeWide() - poll;
            PC_PROFILE_END(PCP_AVPLAYER, start);
            s_pollCount++;
            s_pollUs += cost;
            if (cost > s_maxPollUs) s_maxPollUs = cost;
            if (!s_pending) break;
            if (s_decoded && s_frame.timeStamp <= s_lastPts) {
                s_pending = 0;
                continue;
            }
            if (s_decoded && s_frame.timeStamp - s_lastPts > 100)
                s_ptsGaps += (s_frame.timeStamp - s_lastPts + 33) / 67 - 1;
            s_lastPts = s_frame.timeStamp;
            s_decoded++;
            if (s_decoded == 1) {
                PC_LOG("[h264] lba=%x first decoded frame %ux%u ptsMs=%llu validData=%d\n",
                       s_lba, s_frame.details.video.width, s_frame.details.video.height,
                       (unsigned long long)s_frame.timeStamp, s_frame.pData != NULL);
                ReportAllocations("first-frame");
            }
        }
        int action = PC_FmvFrameAction(s_frame.timeStamp, due);
        if (action == PC_FMV_WAIT) break;
        s_pending = 0;
        if (action == PC_FMV_DROP) {
            s_late++;
            continue;
        }
        unsigned w = s_frame.details.video.width, h = s_frame.details.video.height;
        if (!s_frame.pData || !w || !h || w > 320 || h > 240 || (w % 16) || (h % 16) ||
            !PC_GpuVitaMovieUpload(s_frame.pData, (int)w, (int)h))
            return Fallback("unsupported NV12 frame or GPU upload failure", frame);
        s_lastTime = sceKernelGetProcessTimeWide();
        s_uploadPts = s_frame.timeStamp;
        s_uploaded++;
        if (s_uploaded == 1) {
            SceAvPlayerStreamInfo stream;
            if (sceAvPlayerGetStreamInfo(s_player, 0, &stream) >= 0 && stream.type == SCE_AVPLAYER_VIDEO)
                s_mediaDuration = stream.duration;
            PC_LOG("[h264] first NV12 frame %ux%u ptsMs=%llu startupMs=%llu\n",
                   w, h, (unsigned long long)s_frame.timeStamp,
                   (unsigned long long)((s_lastTime - s_openTime) / 1000));
        }
        return 1;
    }
    if (now - s_lastTime >= (s_uploaded ? 500000 : 750000))
        return Fallback(s_uploaded ? "no usable video frame for 500ms" : "first-frame timeout", frame);
    return 1;
}
