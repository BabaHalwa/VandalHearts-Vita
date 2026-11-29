/* Script the OpenAL sink clock and compare the production refill/worker path. */
#include "pc_spu.c"
#include <assert.h>

static SDL_threadID mainThread;
static ALint sourceState, queued, processed;
static unsigned seqBlocks, pcmBlocks;
static short wave[773], *dying;

static void OnMain(void) { assert(SDL_ThreadID() == mainThread); }
ALCcontext *alcGetCurrentContext(void) { OnMain(); return (ALCcontext *)(uintptr_t)1; }
void alGenSources(ALsizei n, ALuint *source) { OnMain(); assert(n == 1); *source = 1; }
void alGenBuffers(ALsizei n, ALuint *buffers) {
    OnMain();
    for (int i = 0; i < n; i++) buffers[i] = i + 1;
}
void alGetSourcei(ALuint source, ALenum key, ALint *value) {
    OnMain(); assert(source == 1);
    switch (key) {
    case AL_SOURCE_STATE: *value = sourceState; return;
    case AL_BUFFERS_PROCESSED: *value = processed; return;
    case AL_BUFFERS_QUEUED: *value = queued; return;
    default: assert(0);
    }
}
void alSourceUnqueueBuffers(ALuint source, ALsizei count, ALuint *buffers) {
    OnMain(); assert(source == 1 && count == processed && count <= queued);
    for (int i = 0; i < count; i++) buffers[i] = i + 1;
    queued -= count;
    processed = 0;
}
void alBufferData(ALuint buffer, ALenum format, const ALvoid *data, ALsizei bytes, ALsizei rate) {
    OnMain();
    assert(buffer && format == AL_FORMAT_STEREO16 && bytes == 2048 && rate == 44100);
    pcmBlocks++;
    assert(fwrite(data, 1, bytes, stdout) == (size_t)bytes);
}
void alSourceQueueBuffers(ALuint source, ALsizei count, const ALuint *buffers) {
    OnMain(); assert(source == 1 && count == 1 && *buffers && queued < 12);
    queued++;
}
void alSourcePlay(ALuint source) { OnMain(); assert(source == 1); sourceState = AL_PLAYING; }

void PC_SeqAdvanceSamples(int n) {
#ifdef VH_MULTICORE_V2
    if (s_batchRefill) assert(SDL_ThreadID() != mainThread);
    else
#endif
    { OnMain(); assert(seqBlocks == pcmBlocks); }
    assert(n == 512);
    seqBlocks++;
    if (seqBlocks % 13 == 1)
        PC_SpuKeyOn(0, wave, 773, 5, 710, 0x1234, 0.65f, 0.8f, 0x17ff, 0x991b, 1);
    if (seqBlocks % 13 == 5) PC_SpuKeyOff(0);
    if (seqBlocks % 29 == 1) {
        assert(!dying);
        dying = malloc(sizeof(wave));
        assert(dying);
        memcpy(dying, wave, sizeof(wave));
        PC_SpuKeyOn(1, dying, 773, 0, 700, 0xf01, 0.1f, 0.3f, 0x07ff, 0x9005, 0);
    }
}

int main(void) {
    mainThread = SDL_ThreadID();
    assert(!SDL_Init(SDL_INIT_TIMER));
    unsigned seed = 431;
    for (unsigned i = 0; i < 773; i++) {
        seed = seed * 1664525u + 1013904223u;
        wave[i] = (short)((int)(seed >> 16) - 32768);
    }
    const char *setting = getenv("VH_THREADS");
    const int async = setting && strcmp(setting, "1");
    sourceState = AL_INITIAL;
    PC_SpuSetReverb(1, 0.75f);
    for (unsigned tick = 0; tick < 220; tick++) {
        SpuCommitAsync(1); /* identical device-clock point in both modes */
        processed = tick % 21 == 7 ? queued : (ALint)(tick % 5);
        if (processed > queued) processed = queued;
        if (processed == queued && sourceState == AL_PLAYING) sourceState = AL_STOPPED;
        PC_SpuService();
        if (tick % 3 == 0) PC_SpuAsyncPoll();
#ifdef VH_MULTICORE_V2
        /* Match the same externally observed sample boundary. The worker can
         * publish PCM concurrently with poll above before freeing bank data. */
        PC_SpuFenceSequencer();
#endif
        if (dying) {
            PC_SpuStopVoicesUsing(dying);
            free(dying);
            dying = NULL;
        }
        if (tick % 17 == 0) PC_SpuSetMaster(97, 121);
        if (tick % 13 == 0) PC_SpuStopAll();
    }
    assert(async ? s_spuSubmitted > 0 && s_spuWorker.effective == 3 : s_spuSubmitted == 0);
#ifdef VH_MULTICORE_V2
    if (s_batchRefill) {
        assert(s_spuSyncBlocks == 0 && s_spuSubmitted == seqBlocks);
        assert(s_refill.peak == SPU_NUM_BUFFERS && s_refill.refills < s_spuSubmitted);
    }
#endif
    assert(s_spuUnderruns > 0);
    PC_SpuAsyncShutdown();
    PC_SpuAsyncShutdown();
    assert(seqBlocks == pcmBlocks && !s_spuWorker.pending);
    fprintf(stderr, "blocks=%u async=%u stalls=%u underruns=%u\n",
            pcmBlocks, s_spuSubmitted, s_spuFences, s_spuUnderruns);
    SDL_Quit();
    return 0;
}
