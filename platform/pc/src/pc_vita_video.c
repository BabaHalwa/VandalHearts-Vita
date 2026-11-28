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

static SceAvPlayerHandle s_player = -1;
static int s_moduleLoaded;
static int s_pending, s_presented;
static SceAvPlayerFrameInfo s_frame;
static uint64_t s_openTime, s_lastTime;
static unsigned s_uploadedFrames;

static void *Allocate(void *arg, uint32_t alignment, uint32_t size) {
    return memalign(alignment < sizeof(void *) ? sizeof(void *) : alignment, size);
}

static void Deallocate(void *arg, void *ptr) { free(ptr); }

static void *AllocateFrame(void *arg, uint32_t alignment, uint32_t size) {
    const uint32_t granularity = 1024 * 1024;
    void *ptr = NULL;
    SceUID block;
    if (alignment > granularity || size > UINT32_MAX - granularity) return NULL;
    block = sceKernelAllocMemBlock("VHVideoFrame", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW,
                                   (size + granularity - 1) & ~(granularity - 1), NULL);
    if (block < 0) return NULL;
    if (sceKernelGetMemBlockBase(block, &ptr) < 0) sceKernelFreeMemBlock(block);
    return ptr;
}

static void DeallocateFrame(void *arg, void *ptr) {
    if (ptr) {
        SceUID block = sceKernelFindMemBlockByAddr(ptr, 0);
        if (block >= 0) sceKernelFreeMemBlock(block);
    }
}

void PC_VitaVideoClose(void) {
    PC_GpuVitaMovieClear();
    if (s_player >= 0) {
        sceAvPlayerStop(s_player);
        sceAvPlayerClose(s_player);
        PC_LOG( "[h264] closed after %u uploaded frames\n", s_uploadedFrames);
    }
    s_player = -1;
    s_pending = s_presented = 0;
    s_uploadedFrames = 0;
}

int PC_VitaVideoOpen(int lba) {
    const char *setting = getenv("VH_VITA_H264");
    char dir[512], path[560];
    FILE *probe;
    SceAvPlayerInitData init = {0};
    int result;
    if (!setting || strcmp(setting, "1")) return 0;
    if (!PC_GetDeployDir(dir, sizeof(dir))) return 0;
    snprintf(path, sizeof(path), "%s/movies/%x.mp4", dir, lba);
    probe = fopen(path, "rb");
    if (!probe) {
        PC_LOG("[h264] replacement unavailable: %s\n", path);
        return 0;
    }
    fclose(probe);

    if (!s_moduleLoaded) {
        result = sceSysmoduleLoadModule(SCE_SYSMODULE_AVPLAYER);
        if (result < 0) {
            PC_LOG( "[h264] AVPlayer module load failed: 0x%08x\n", (unsigned)result);
            return 0;
        }
        s_moduleLoaded = 1;
    }
    init.memoryReplacement.allocate = Allocate;
    init.memoryReplacement.deallocate = Deallocate;
    init.memoryReplacement.allocateTexture = AllocateFrame;
    init.memoryReplacement.deallocateTexture = DeallocateFrame;
    init.basePriority = 0xa0;
    init.numOutputVideoFrameBuffers = 3;
    init.autoStart = SCE_TRUE;
    s_player = sceAvPlayerInit(&init);
    if (s_player < 0) {
        PC_LOG( "[h264] AVPlayer init failed: 0x%08x\n", (unsigned)s_player);
        return 0;
    }
    result = sceAvPlayerAddSource(s_player, path);
    if (result < 0) {
        PC_LOG( "[h264] could not open %s: 0x%08x\n", path, (unsigned)result);
        PC_VitaVideoClose();
        return 0;
    }
    s_openTime = s_lastTime = sceKernelGetProcessTimeWide();
    PC_LOG( "[h264] started %s\n", path);
    return 1;
}

int PC_VitaVideoStep(int frame) {
    uint64_t now = sceKernelGetProcessTimeWide();
    uint64_t due = (uint64_t)(frame > 0 ? frame - 1 : 0) * 1000 / 15;
    if (s_player < 0 || PC_OverlayIsOpen()) return 0;
    if (!s_pending) {
        PcProfileTime start = PC_PROFILE_START();
        s_pending = sceAvPlayerGetVideoData(s_player, &s_frame);
        PC_PROFILE_END(PCP_AVPLAYER, start);
    }
    if (s_pending) {
        /* AVPlayer has its own clock. Hold its picture until the original movie
         * tick is due. XA remains owned by the game. */
        if (s_frame.timeStamp > due + 250 || (s_presented && s_frame.timeStamp + 250 < due))
            return 0;
        if (s_frame.timeStamp <= due + 34) {
            unsigned w = s_frame.details.video.width, h = s_frame.details.video.height;
            if (!s_frame.pData || !w || !h || w > 320 || h > 240 || (w % 16) || (h % 16) ||
                !PC_GpuVitaMovieUpload(s_frame.pData, (int)w, (int)h)) return 0;
            s_pending = 0;
            s_presented = 1;
            s_lastTime = now;
            s_uploadedFrames++;
            if (s_uploadedFrames == 1)
                PC_LOG( "[h264] first NV12 frame %ux%u, timestamp %llu ms\n",
                        w, h, (unsigned long long)s_frame.timeStamp);
        }
        return 1;
    }
    /* Bounded grace for asynchronous startup and the normal tail of a movie. */
    return s_presented ? now - s_lastTime < 500000 : now - s_openTime < 750000;
}
