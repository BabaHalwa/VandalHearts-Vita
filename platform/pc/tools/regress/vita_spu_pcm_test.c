/* Compile once with and once without VH_VITA_FAST_SPU, then compare stdout. */
#include "pc_spu.c"
#include <assert.h>

int main(void) {
    static short pcm[3][769], output[901 * 2];
    unsigned sample = 0x4217u;
    for (unsigned bank = 0; bank < 3; ++bank)
        for (unsigned i = 0; i < sizeof(pcm[0])/sizeof(*pcm[0]); ++i) {
            sample = sample * 1664525u + 1013904223u;
            pcm[bank][i] = (short)((int)(sample >> 16) - 32768);
        }
    static const int blockSizes[] = {1, 3, 17, 512, 901};
    PC_SpuSetReverb(1, 0.75f);
    for (unsigned block = 0; block < 860; ++block) {
        if (block % 47 == 1)
            for (int voice = 0; voice < SPU_VOICES; ++voice)
                PC_SpuKeyOn(voice, pcm[voice % 3], 769, voice % 3 ? 30 : -1,
                             voice % 3 == 1 ? 33 : voice % 3 == 2 ? 577 : -1,
                             0x112u + 527u * voice, 0.25f, (voice & 1) ? 0.5f : 0.125f,
                             0x01ff, 0x3ff2, voice & 1);
        if (block % 47 == 5)
            for (int voice = 0; voice < SPU_VOICES; voice += 3) PC_SpuKeyOff(voice);
        if (block % 47 == 11) PC_SpuStopVoicesUsing(pcm[2]);
        if (block % 47 == 15) PC_SpuStopAll();
        if (block % 17 == 9) PC_SpuSetReverb(0, 0.5f);
        if (block % 17 == 13) PC_SpuSetReverb(1, 0.75f);
        if (block % 29 == 10) PC_SpuSetMaster(103, 127);
        if (block % 29 == 18) PC_SpuSetMaster(127, 94);
        int frames = blockSizes[block % (sizeof(blockSizes)/sizeof(*blockSizes))];
        SpuRenderBlock(output, frames);
        assert(fwrite(output, sizeof(*output) * 2, frames, stdout) == (size_t)frames);
    }
    return 0;
}
