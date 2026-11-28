#ifndef VH_PC_BENCH_PIXELS_H
#define VH_PC_BENCH_PIXELS_H

#include <stdint.h>
#include "pc_gpu_internal.h"

enum { BENCH_PIXEL_PAGES = 2, BENCH_PAGE_W = 320, BENCH_PAGE_H = 240 };

typedef struct {
    uint32_t x, y, width, height, pitch, front, valid, dirty;
} BenchPixelPage;

typedef struct {
    BenchPixelPage page[BENCH_PIXEL_PAGES];
    unsigned short shadow[PC_GPU_VRAM_H][PC_GPU_VRAM_W];
    unsigned short native[PC_GPU_VRAM_H][PC_GPU_VRAM_W];
    uint32_t abgr[BENCH_PIXEL_PAGES][BENCH_PAGE_H][BENCH_PAGE_W];
} BenchPixelSnapshot;

void PC_VitaGpuBenchCapturePixels(BenchPixelSnapshot *pixels);
/* Bit 0 = CPU VRAM, 1 = ownership/metadata, 2/3 = raw draw page 0/1. */
unsigned PC_VitaGpuBenchComparePixels(const BenchPixelSnapshot *before);

#endif
