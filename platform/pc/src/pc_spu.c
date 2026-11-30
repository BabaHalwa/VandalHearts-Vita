/* Software SPU: a sample-accurate PS1 SPU voice renderer (decoded-ADPCM stepping at the SPU pitch
 * rate, Gaussian interpolation, ADSR, STUDIO_C reverb) summed into one stereo 44100 Hz OpenAL
 * stream; behaviour per psx-spx. See docs/pc-port/subsystems/spu.md, "The software SPU". */
#if defined(__APPLE__)
#include <OpenAL/al.h>
#include <OpenAL/alc.h>
#else
#include <AL/al.h>
#include <AL/alc.h>
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc_profile.h"
#ifdef VH_SPU_ASYNC
#include <SDL2/SDL.h>
#include <stdint.h>
#include "pc_spu_async.h"
#include "pc_vita_log.h"
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#endif
static void SpuCommitAsync(int wait);
#ifdef VH_MULTICORE_V2
#define SPU_FENCE() PC_SpuRefillFence()
#else
#define SPU_FENCE() SpuCommitAsync(1)
#endif
#else
#define SPU_FENCE() ((void)0)
#endif

#define SPU_VOICES        32          /* matches libsnd.c MAX_VOICES (voice indices)          */
#if defined(VH_VITA_FAST_SPU) && defined(__ARM_NEON)
#include <arm_neon.h>
static short s_gaussPacked[256][4];
#endif

#define SPU_RATE          44100
#define SPU_BLOCK_FRAMES  512         /* ~11.6 ms per block (sequencer advance granularity)   */
#define SPU_NUM_BUFFERS   12          /* ~140 ms pool: fewer underruns on game-thread hitches  */
#define SPU_UNITY_STEP    0x1000      /* VxPitch 0x1000 = 1.0x (per psx-spx)                  */
#define SPU_MAX_STEP      0x4000      /* clamp to 176.4 kHz                                   */
#define ADSR_MAX          0x7fff
#define ADSR_STEP_BIT     0x8000u

enum { ADSR_OFF, ADSR_ATTACK, ADSR_DECAY, ADSR_SUSTAIN, ADSR_RELEASE };

typedef struct {
    const short *pcm;                 /* decoded PCM (owned by libsnd's VAB)                  */
    int          len;                 /* sample count                                        */
    int          loopS, loopE;        /* sustain loop [loopS,loopE), or loopE<=loopS = none   */
    int          active;
    int          revOn;               /* VagAtr.mode bit2 -- this voice feeds the reverb send
                                       * (hardware's per-voice EON). The music bank's tones all
                                       * carry mode=4, every SFX bank's mode=0, so SFX are dry. */
    int          looped;              /* 1 once the sustain loop has wrapped at least once;
                                       * makes the Gaussian history fetch loop-aware (see
                                       * SpuGetSample -- hardware keeps a running 4-sample
                                       * shift register, so its history never sees pre-loop
                                       * data after a wrap). */
    unsigned long long phase;         /* 20.12 fixed-point sample position                   */
    unsigned int step;                /* VxPitch (0x1000 = unity)                            */
    int          dbgVag, dbgProg, dbgNote;  /* identity for the VH_SPU_TRACE rows             */
    float        gainL, gainR;        /* per-voice L/R note volume, 0..1 (velocity*chan*seq*
                                       * vol*pan); hardware has independent VolL/VolR per voice,
                                       * which is what carries the tone pan / SEQ channel pan. */
    /* Sample-accurate ADSR (psx-spx "Volume and ADSR Generator"). */
    int          adsrLevel;           /* 0..0x7fff current envelope level                     */
    unsigned int adsrCounter;         /* 15-bit fractional rate counter                       */
    int          adsrPhase;           /* enum ADSR_*                                          */
    /* decoded from adsr1/adsr2 at key-on */
    int arShift, arStep, aExp;        /* attack  shift/step/exponential                       */
    int drShift;                      /* decay   shift (always exp decrease)                  */
    int slTarget;                     /* sustain target level = min(0x7fff,(SL+1)<<11)        */
    int srShift, srStep, sExp, sDec;  /* sustain shift/step/exp/decreasing                    */
    int rrShift, rExp;                /* release shift/exponential (always decrease)          */
} SpuVoice;

static SpuVoice s_v[SPU_VOICES];
static float    s_masterL = 1.0f, s_masterR = 1.0f;

static int Clamp16(int x) { return x < -32768 ? -32768 : (x > 32767 ? 32767 : x); }

/* Reference-matching EQ tilt, compiled but unreachable (s_analogOn is fixed at 0): a spectral
 * correction fitted to a mix that lacked the square law, which over-corrects with it in place.
 * See docs/pc-port/subsystems/spu.md, "Gotchas / notes". */
static int   s_analogOn = -1;
static float s_bassK = 2.0f, s_bassA, s_trebK = 0.6f, s_trebA;
static float s_bassLP[2], s_trebLP[2];
static float EnvF(const char *k, float d){ const char *e=getenv(k); return e?(float)atof(e):d; }
static void AnalogInit(void) {
    if (s_analogOn >= 0) return;
    /* Hardwired off; the VH_SPU_BASS/TREB parameters only feed the unreachable filter. */
    s_analogOn = 0;
    s_bassK = EnvF("VH_SPU_BASS", 2.0f);           /* sub-bass boost amount (fit: ~4->1.4dB) */
    s_trebK = EnvF("VH_SPU_TREB", 0.6f);           /* treble softening 0..1                   */
    s_bassA = 1.0f - (float)exp(-2.0 * 3.14159265 * EnvF("VH_SPU_BASSFC", 70.0f)  / SPU_RATE);
    s_trebA = 1.0f - (float)exp(-2.0 * 3.14159265 * EnvF("VH_SPU_TREBFC", 4500.0f)/ SPU_RATE);
}
static float AnalogCh(float x, int c) {
    float b, y;
    s_bassLP[c] += s_bassA * (x - s_bassLP[c]);    /* lowpassed sub-bass  */
    b = x + s_bassK * s_bassLP[c];                 /* + boost             */
    s_trebLP[c] += s_trebA * (b - s_trebLP[c]);    /* lowpassed (darker)  */
    y = (1.0f - s_trebK) * b + s_trebK * s_trebLP[c];
    return y;
}

/* ---- OpenAL streaming sink (mirrors pc_xa.c) ---- */
static ALuint s_source = 0;
static ALuint s_bufFree[SPU_NUM_BUFFERS];
static int    s_bufFreeCount = 0;
static int    s_alReady = 0;
static int    s_started = 0;

void PC_SpuSetMaster(int l127, int r127) {
    SPU_FENCE();
    s_masterL = (l127 < 0 ? 0 : l127) / 127.0f;
    s_masterR = (r127 < 0 ? 0 : r127) / 127.0f;
}

/* Decode the PS1 ADSR1/ADSR2 words into per-phase shift/step/mode fields
 * (psx-spx "Volume and ADSR Generator"). */
static void SpuDecodeAdsr(SpuVoice *v, unsigned short adsr1, unsigned short adsr2) {
    int ar = (adsr1 >> 8) & 0x7f;
    int sr = (adsr2 >> 6) & 0x7f;
    int sl = adsr1 & 0xf;
    v->arShift = (ar >> 2) & 0x1f; v->arStep = ar & 3; v->aExp = (adsr1 & 0x8000) != 0;
    v->drShift = (adsr1 >> 4) & 0xf;
    v->slTarget = ((sl + 1) << 11); if (v->slTarget > ADSR_MAX) v->slTarget = ADSR_MAX;
    v->srShift = (sr >> 2) & 0x1f; v->srStep = sr & 3;
    v->sExp = (adsr2 & 0x8000) != 0; v->sDec = (adsr2 & 0x4000) != 0;
    v->rrShift = adsr2 & 0x1f; v->rExp = (adsr2 & 0x20) != 0;
}

void PC_SpuKeyOn(int voice, const short *pcm, int len, int loopS, int loopE,
                 unsigned int step, float gainL, float gainR,
                 unsigned short adsr1, unsigned short adsr2, int revOn) {
    SpuVoice *v;
    if (voice < 0 || voice >= SPU_VOICES || !pcm || len <= 0) return;
    SPU_FENCE();
    if (step < 1) step = 1;
    if (step > SPU_MAX_STEP) step = SPU_MAX_STEP;
    v = &s_v[voice];
    v->pcm = pcm; v->len = len;
    v->loopS = loopS; v->loopE = loopE;
    v->phase = 0;
    v->looped = 0;               /* history starts cleared, as on a hardware key-on */
    v->revOn = revOn;            /* VagAtr.mode bit2 -- hardware's per-voice EON */
    v->step = step;
    v->gainL = gainL < 0.0f ? 0.0f : gainL;
    v->gainR = gainR < 0.0f ? 0.0f : gainR;
    SpuDecodeAdsr(v, adsr1, adsr2);
    v->adsrLevel = 0;
    v->adsrCounter = 0;
    v->adsrPhase = ADSR_ATTACK;
    v->active = 1;
}

/* Tag a voice with the sample/program/note it plays, so the VH_SPU_TRACE rows identify which
 * VAG each note uses. Called right after PC_SpuKeyOn by libsnd. */
void PC_SpuSetVoiceDebugId(int voice, int vag, int prog, int note) {
    SPU_FENCE();
    if (voice < 0 || voice >= SPU_VOICES) return;
    s_v[voice].dbgVag = vag; s_v[voice].dbgProg = prog; s_v[voice].dbgNote = note;
}

void PC_SpuKeyOff(int voice) {
    SPU_FENCE();
    if (voice < 0 || voice >= SPU_VOICES) return;
    if (s_v[voice].active) s_v[voice].adsrPhase = ADSR_RELEASE;
}

/* One 44100Hz envelope step (psx-spx "Envelope Operation"; phaseNegative is always
 * false for normal ADSR, so it's dropped). Updates v->adsrLevel in place. */
static void SpuAdsrRunStep(SpuVoice *v, int shift, int stepv, int exponential, int decreasing,
                           int rateAllOnes) {
    int adsrStep;
    unsigned int inc, counter;
    if (rateAllOnes) return;
    adsrStep = 7 - stepv;
    if (decreasing) adsrStep = ~adsrStep;
    if (shift < 11) adsrStep <<= (11 - shift);
    inc = ADSR_STEP_BIT;
    if (shift > 11) { int s = shift - 11; inc = (s < 31) ? (ADSR_STEP_BIT >> s) : 0; }
    if (exponential && !decreasing && v->adsrLevel > 0x6000) {
        if (shift < 10) adsrStep >>= 2;
        else if (shift >= 11) inc >>= 2;
        else { adsrStep >>= 1; inc >>= 1; }
    } else if (exponential && decreasing) {
        adsrStep = (int)(((long long)adsrStep * v->adsrLevel) / 0x8000);
        if (v->adsrPhase == ADSR_RELEASE && adsrStep == 0 && v->adsrLevel > 0) adsrStep = -1;
    }
    if (inc == 0) inc = 1;
    counter = v->adsrCounter + inc;
    v->adsrCounter = counter & (ADSR_STEP_BIT - 1);
    if ((counter & ADSR_STEP_BIT) == 0) return;      /* not time to step yet */
    v->adsrLevel += adsrStep;
    if (!decreasing) { if (v->adsrLevel > ADSR_MAX) v->adsrLevel = ADSR_MAX;
                       else if (v->adsrLevel < 0) v->adsrLevel = 0; }
    else if (v->adsrLevel < 0) v->adsrLevel = 0;
}

/* Advance the phase machine by one output sample. Returns 0 when the voice
 * has finished (release reached zero) -> caller deactivates. */
static int SpuAdsrAdvance(SpuVoice *v) {
    switch (v->adsrPhase) {
    case ADSR_ATTACK: {
        int allOnes = ((v->arStep & 3) | (v->arShift << 2)) == 0x7f;
        SpuAdsrRunStep(v, v->arShift, v->arStep, v->aExp, 0, allOnes);
        if (v->adsrLevel >= ADSR_MAX) { v->adsrLevel = ADSR_MAX; v->adsrPhase = ADSR_DECAY; }
        break; }
    case ADSR_DECAY:
        if (v->adsrLevel <= v->slTarget) { v->adsrLevel = v->slTarget; v->adsrPhase = ADSR_SUSTAIN; break; }
        SpuAdsrRunStep(v, v->drShift, 0, 1, 1, 0);
        if (v->adsrLevel <= v->slTarget) { v->adsrLevel = v->slTarget; v->adsrPhase = ADSR_SUSTAIN; }
        break;
    case ADSR_SUSTAIN: {
        int allOnes = ((v->srStep & 3) | (v->srShift << 2)) == 0x7f;
        SpuAdsrRunStep(v, v->srShift, v->srStep, v->sExp, v->sDec, allOnes);
        /* A sustain-decrease that has faded to 0 is silent forever (a looping SFX with no key-off
         * ends exactly this way -- most SFX end via ADSR, not key-off). Free the voice so it
         * does not hog the pool. */
        if (v->sDec && v->adsrLevel <= 0) return 0;
        break; }
    case ADSR_RELEASE:
        if (v->adsrLevel <= 0) return 0;
        SpuAdsrRunStep(v, v->rrShift, 0, v->rExp, 1, v->rrShift == 0x1f);
        if (v->adsrLevel <= 0) return 0;
        break;
    default: return 0;
    }
    return 1;
}

void PC_SpuStopAll(void) {
    SPU_FENCE();
    int i;
    for (i = 0; i < SPU_VOICES; i++) { s_v[i].active = 0; s_v[i].adsrPhase = ADSR_OFF; }
}

/* A VAB bank is about to free its decoded PCM (SsVabClose); hard-stop every voice still
 * pointing at it, including ones in RELEASE -- a releasing voice keeps reading v->pcm each
 * render (see SpuGetSample), so only stopping outright (not key-off) is safe here. */
void PC_SpuStopVoicesUsing(const short *pcm) {
    int i;
    if (!pcm) return;
    SPU_FENCE();
    for (i = 0; i < SPU_VOICES; i++) {
        if (s_v[i].pcm == pcm) { s_v[i].active = 0; s_v[i].adsrPhase = ADSR_OFF; }
    }
}

/* So libsnd's voice allocator (which keys off s_voices[].active) can track when a
 * software-SPU note has finished on its own (one-shot end or release). */
int PC_SpuVoiceActive(int voice) {
    if (voice < 0 || voice >= SPU_VOICES) return 0;
    SPU_FENCE();
    return s_v[voice].active;
}

/* True if the voice is not held any more (release tail or off), i.e. its note-off has happened
 * and it fades on its own. Lets the SEQ layer tell a stuck (still-held) orphan from a normally
 * releasing voice. */
int PC_SpuVoiceReleasing(int voice) {
    if (voice < 0 || voice >= SPU_VOICES) return 1;
    SPU_FENCE();
    return s_v[voice].adsrPhase == ADSR_RELEASE || s_v[voice].adsrPhase == ADSR_OFF;
}

/* PS1 SPU 4-point Gaussian interpolation table (psx-spx). */
static const short s_gauss[512] = {
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    0,0,0,0,0,0,0,1,1,1,1,2,2,2,3,3,
    3,4,4,5,5,6,7,7,8,9,9,10,11,12,13,14,
    15,16,17,18,19,21,22,24,25,27,28,30,32,33,35,37,
    39,41,44,46,48,51,53,56,58,61,64,67,70,73,77,80,
    84,87,91,95,99,103,107,111,116,120,125,130,135,140,145,150,
    156,161,167,173,179,186,192,199,205,212,219,227,234,242,250,257,
    266,274,283,291,300,309,319,328,338,348,358,369,379,390,401,412,
    424,436,448,460,473,485,498,512,525,539,553,567,582,597,612,627,
    643,659,675,692,708,726,743,761,779,797,816,835,854,874,894,914,
    935,956,977,999,1020,1043,1066,1089,1112,1136,1160,1184,1209,1234,1260,1286,
    1312,1339,1366,1394,1422,1450,1479,1508,1537,1567,1598,1628,1660,1691,1723,1756,
    1789,1822,1856,1890,1924,1959,1995,2031,2067,2104,2141,2179,2217,2256,2295,2334,
    2374,2415,2456,2497,2539,2582,2624,2668,2712,2756,2801,2846,2892,2938,2985,3032,
    3079,3128,3176,3225,3275,3325,3376,3427,3479,3531,3584,3637,3691,3745,3799,3855,
    3910,3967,4023,4081,4138,4197,4255,4315,4374,4435,4495,4557,4619,4681,4744,4807,
    4871,4935,5000,5065,5131,5197,5264,5332,5399,5468,5536,5606,5676,5746,5817,5888,
    5959,6032,6104,6177,6251,6325,6400,6475,6550,6626,6702,6779,6856,6934,7012,7091,
    7170,7249,7329,7409,7490,7571,7653,7735,7817,7900,7983,8066,8150,8234,8319,8404,
    8489,8575,8661,8748,8834,8922,9009,9097,9185,9273,9362,9451,9541,9630,9720,9811,
    9901,9992,10083,10174,10266,10358,10450,10542,10635,10727,10820,10913,11007,11100,11194,11288,
    11382,11476,11571,11665,11760,11855,11950,12045,12140,12236,12331,12427,12522,12618,12714,12809,
    12905,13001,13097,13193,13289,13385,13481,13577,13673,13769,13865,13961,14056,14152,14248,14343,
    14439,14534,14630,14725,14820,14915,15010,15104,15199,15293,15387,15481,15575,15669,15762,15855,
    15948,16041,16133,16226,16317,16409,16500,16592,16682,16773,16863,16953,17042,17131,17220,17308,
    17396,17484,17571,17658,17744,17830,17916,18001,18086,18170,18254,18337,18420,18502,18584,18665,
    18746,18826,18905,18985,19063,19141,19219,19295,19372,19447,19522,19597,19671,19744,19816,19888,
    19959,20030,20100,20169,20238,20306,20373,20439,20505,20570,20634,20698,20760,20822,20884,20944,
    21004,21063,21121,21178,21235,21290,21345,21399,21452,21505,21556,21607,21657,21706,21754,21801,
    21848,21893,21938,21982,22025,22066,22107,22148,22187,22225,22262,22299,22334,22369,22402,22435,
    22467,22498,22527,22556,22584,22611,22637,22662,22686,22709,22731,22752,22772,22791,22809,22826,
    22842,22857,22872,22885,22897,22908,22918,22927,22935,22942,22948,22953,22957,22960,22962,22963 };

#if defined(VH_VITA_FAST_SPU) && defined(__ARM_NEON)
static void InitGaussianWeights(void) {
    static int ready;
    if (ready) return;
    for (int i = 0; i < 256; ++i) {
        s_gaussPacked[i][0] = s_gauss[255-i];
        s_gaussPacked[i][1] = s_gauss[511-i];
        s_gaussPacked[i][2] = s_gauss[256+i];
        s_gaussPacked[i][3] = s_gauss[i];
    }
    ready = 1;
}
#endif

/* Loop-aware PCM fetch; out-of-range reads 0 (a keyed-on voice starts with cleared history).
 * After a sustain-loop wrap the three samples "before" loopS are loopE-1..loopE-3, not the pre-loop
 * attack data: hardware keeps a running 4-sample shift register rather than indexing backwards. */
static int SpuGetSample(const SpuVoice *v, int idx) {
    if (v->looped && v->loopE > v->loopS && idx < v->loopS)
        idx = v->loopE - (v->loopS - idx);   /* wrap the history back into the loop tail */
    if (idx < 0 || idx >= v->len) return 0;
    return v->pcm[idx];
}

/* Read one interpolated sample from a voice (4-point Gaussian; psx-spx). The
 * gauss index is bits 4..11 of the 12-frac-bit pitch counter. */
static float SpuVoiceSample(const SpuVoice *v) {
    int idx = (int)(v->phase >> 12);
    int gi  = (int)((v->phase >> 4) & 0xff);
    int s3, s2, s1, s0;
    if (idx >= 3 && idx < v->len && (!v->looped || idx - 3 >= v->loopS)) {
        const short *samples = &v->pcm[idx - 3];
#if defined(VH_VITA_FAST_SPU) && defined(__ARM_NEON)
        /* Retain the PS1's per-product shift before summing the four taps. */
        int32x4_t taps = vshrq_n_s32(vmull_s16(vld1_s16(samples), vld1_s16(s_gaussPacked[gi])), 15);
        int32x2_t pairs = vpadd_s32(vget_low_s32(taps), vget_high_s32(taps));
        return (float)Clamp16(vget_lane_s32(vpadd_s32(pairs, pairs), 0));
#else
        s3 = samples[0]; s2 = samples[1]; s1 = samples[2]; s0 = samples[3];
#endif
    } else {
        s3 = SpuGetSample(v, idx - 3);
        s2 = SpuGetSample(v, idx - 2);
        s1 = SpuGetSample(v, idx - 1);
        s0 = SpuGetSample(v, idx);
    }
    int out = (s_gauss[0xff - gi] * s3) >> 15;
    out    += (s_gauss[0x1ff - gi] * s2) >> 15;
    out    += (s_gauss[0x100 + gi] * s1) >> 15;
    out    += (s_gauss[gi]        * s0) >> 15;
    return (float)Clamp16(out);
}

/* Advance a voice's phase by one output sample; handle loop / end. */
static void SpuVoiceAdvance(SpuVoice *v) {
    v->phase += v->step;
    if (v->loopE > v->loopS && v->loopS >= 0) {
        unsigned long long loopEndPh = (unsigned long long)v->loopE << 12;
        unsigned long long loopLenPh = (unsigned long long)(v->loopE - v->loopS) << 12;
        while (v->phase >= loopEndPh) { v->phase -= loopLenPh; v->looped = 1; }
    } else if ((int)(v->phase >> 12) >= v->len) {
        v->active = 0;               /* one-shot finished */
    }
}

/* ---- SPU reverb: the PS1 comb/all-pass network over a work buffer, run at 22050 Hz with a
 * 39-tap FIR resampling the 44100 Hz in/out (psx-spx). The game selects SPU_REV_MODE_STUDIO_C,
 * so only that preset is embedded; only voices with VagAtr.mode bit 2 feed the send. */
#define REV_FIR_TAPS 39
#define REV_SAMPLES  0x37F0            /* STUDIO_C size: 0x6FE0 bytes / 2 */

/* register indices (preset order, psx-spx) */
enum { R_DAPF1, R_DAPF2, R_VIIR, R_VCOMB1, R_VCOMB2, R_VCOMB3, R_VCOMB4, R_VWALL,
       R_VAPF1, R_VAPF2, R_MLSAME, R_MRSAME, R_MLCOMB1, R_MRCOMB1, R_MLCOMB2, R_MRCOMB2,
       R_DLSAME, R_DRSAME, R_MLDIFF, R_MRDIFF, R_MLCOMB3, R_MRCOMB3, R_MLCOMB4, R_MRCOMB4,
       R_DLDIFF, R_DRDIFF, R_MLAPF1, R_MRAPF1, R_MLAPF2, R_MRAPF2, R_VLIN, R_VRIN, R_REGS };

static const short s_revFir[REV_FIR_TAPS] = {
    -0x0001,0x0000,0x0002,0x0000,-0x000A,0x0000,0x0023,0x0000,-0x0067,0x0000,0x010A,0x0000,-0x0268,
    0x0000,0x0534,0x0000,-0x0B90,0x0000,0x2806,0x4000,0x2806,0x0000,-0x0B90,0x0000,0x0534,0x0000,
    -0x0268,0x0000,0x010A,0x0000,-0x0067,0x0000,0x0023,0x0000,-0x000A,0x0000,0x0002,0x0000,-0x0001 };

static const short s_revStudioC[R_REGS] = {
    (short)0x00E3,(short)0x00A9,(short)0x6F60,(short)0x4FA8,(short)0xBCE0,(short)0x4510,(short)0xBEF0,(short)0xA680,
    (short)0x5680,(short)0x52C0,(short)0x0DFB,(short)0x0B58,(short)0x0D09,(short)0x0A3C,(short)0x0BD9,(short)0x0973,
    (short)0x0B59,(short)0x08DA,(short)0x08D9,(short)0x05E9,(short)0x07EC,(short)0x04B0,(short)0x06EF,(short)0x03D2,
    (short)0x05EA,(short)0x031D,(short)0x031C,(short)0x0238,(short)0x0154,(short)0x00AA,(short)0x8000,(short)0x8000 };

static struct {
    short buf[REV_SAMPLES];
    short inHistL[2 * REV_FIR_TAPS], inHistR[2 * REV_FIR_TAPS];
    short outHistL[2 * REV_FIR_TAPS], outHistR[2 * REV_FIR_TAPS];
    int cursor, inCur, outCur, phase, excited;
} s_rev;
static int   s_revOn = 0;
static float s_revDepth = 0.0f;         /* 0..1 wet mix, from SsUtSetReverbDepth */

/* Wet-mix reverb depth, driven by the game via SsUtSetReverbDepth (pushed each VSync). */
void PC_SpuSetReverb(int on, float depth) {
    SPU_FENCE();
    s_revOn = on;
    s_revDepth = depth;
}

#ifdef VH_VITA_FAST_SPU
static unsigned short s_revOffsets[R_REGS];
static void InitReverbOffsets(void) {
    static int ready;
    if (ready) return;
    for (int i = 0; i < R_REGS; ++i)
        s_revOffsets[i] = ((unsigned short)s_revStudioC[i] * 4u) % REV_SAMPLES;
    ready = 1;
}
static int RevOff(int reg) { return s_revOffsets[reg]; }
/* The cursor is already wrapped and either a table offset, offset minus
 * one, or the difference between two offsets is added to it. One wrap
 * suffices in either direction. */
static int RevWrap(int i) {
    if (i < 0) return i + REV_SAMPLES;
    return i >= REV_SAMPLES ? i - REV_SAMPLES : i;
}
#else
static int RevOff(int reg){ return (int)((unsigned short)s_revStudioC[reg]) * 4; }
static int RevWrap(int i){ i %= REV_SAMPLES; if (i < 0) i += REV_SAMPLES; return i; }
#endif
static int RevRd(int reg, int d){ return s_rev.buf[RevWrap(s_rev.cursor + RevOff(reg) + d)]; }
static int RevRdAt(int off){ return s_rev.buf[RevWrap(s_rev.cursor + off)]; }
static void RevWr(int reg, int v){ s_rev.buf[RevWrap(s_rev.cursor + RevOff(reg))] = (short)Clamp16(v); }
static int RevMul(int s, short vol){ return (int)(((long long)s * (int)vol) / 0x8000); }
static void RevPush(short *hist, int index, int sample) {
    hist[index] = hist[index + REV_FIR_TAPS] = (short)Clamp16(sample);
}

static int RevNext(int index) { return index + 1 == REV_FIR_TAPS ? 0 : index + 1; }

static long long RevFirEven(const short *h) {
    long long sum = 0;
    for (int i = 0; i < 19; i += 2)
        sum += (int)s_revFir[i] * ((int)h[i] + h[38-i]);
    return sum;
}

static int RevFir(const short *history, int cur) {
    const short *h = history + cur;
    long long sum = (int)s_revFir[19] * h[19] + RevFirEven(h);
    return Clamp16((int)(sum / 0x8000));
}

static int RevUpsample(const short *history) {
#ifdef VH_VITA_FAST_SPU
    const short *h = history + s_rev.outCur;
    /* The output ring alternates a network sample and zero. With an
     * even-tap sample newest, the center tap sees zero. On the other
     * phase every even tap sees zero. Keep the same truncation and clamp. */
    long long sum = s_rev.phase ? (int)s_revFir[19] * h[19] : RevFirEven(h);
    return Clamp16(Clamp16((int)(sum / 0x8000)) * 2);
#else
    return Clamp16(RevFir(history, s_rev.outCur) * 2);
#endif
}
static int RevReflect(int in, int fbReg, int wrReg){
    int prev = RevRd(wrReg, -1);
    int fb = RevMul(RevRd(fbReg, 0), s_revStudioC[R_VWALL]);
    int val = RevMul(in + fb - prev, s_revStudioC[R_VIIR]) + prev;
    return val; }
static int RevComb(int base){
    int v = RevMul(RevRd(base, 0), s_revStudioC[R_VCOMB1]);
    v += RevMul(RevRd(base + 2, 0), s_revStudioC[R_VCOMB2]);
    v += RevMul(RevRd(base + 8, 0), s_revStudioC[R_VCOMB3]);
    v += RevMul(RevRd(base + 10, 0), s_revStudioC[R_VCOMB4]);
    return v; }
static int RevApf(int in, int apfReg, int dReg, int volReg){
    int delta = RevOff(apfReg) - RevOff(dReg);
    int delayed = RevRdAt(delta);
    int stored = in - RevMul(delayed, s_revStudioC[volReg]);
    RevWr(apfReg, stored);
    delayed = RevRdAt(delta);
    return delayed + RevMul(stored, s_revStudioC[volReg]); }

/* Process one 44100Hz stereo sample; returns depth-scaled wet L/R. */
static void RevProcess(int sendL, int sendR, int *wetL, int *wetR) {
    int lin, rin, sameL, sameR, diffL, diffR, oL, oR;
    if (sendL || sendR) s_rev.excited = 1;
    if (!s_rev.excited) {
        /* The whole network is still zero. Advance every clock exactly. */
        s_rev.inCur = RevNext(s_rev.inCur);
        s_rev.outCur = RevNext(s_rev.outCur);
        s_rev.phase ^= 1;
        if (s_rev.phase == 0 && ++s_rev.cursor == REV_SAMPLES) s_rev.cursor = 0;
        *wetL = *wetR = 0;
        return;
    }
    RevPush(s_rev.inHistL, s_rev.inCur, sendL);
    RevPush(s_rev.inHistR, s_rev.inCur, sendR);
    s_rev.inCur = RevNext(s_rev.inCur);
    s_rev.phase ^= 1;
    if (s_rev.phase == 0) {                 /* process at 22050Hz (every other sample) */
        lin = RevMul(RevFir(s_rev.inHistL, s_rev.inCur), s_revStudioC[R_VLIN]);
        rin = RevMul(RevFir(s_rev.inHistR, s_rev.inCur), s_revStudioC[R_VRIN]);
        sameL = RevReflect(lin, R_DLSAME, R_MLSAME);
        sameR = RevReflect(rin, R_DRSAME, R_MRSAME);
        diffL = RevReflect(lin, R_DRDIFF, R_MLDIFF);
        diffR = RevReflect(rin, R_DLDIFF, R_MRDIFF);
        RevWr(R_MLSAME, sameL); RevWr(R_MRSAME, sameR);
        RevWr(R_MLDIFF, diffL); RevWr(R_MRDIFF, diffR);
        oL = RevComb(R_MLCOMB1); oR = RevComb(R_MRCOMB1);
        oL = RevApf(oL, R_MLAPF1, R_DAPF1, R_VAPF1); oR = RevApf(oR, R_MRAPF1, R_DAPF1, R_VAPF1);
        oL = RevApf(oL, R_MLAPF2, R_DAPF2, R_VAPF2); oR = RevApf(oR, R_MRAPF2, R_DAPF2, R_VAPF2);
        RevPush(s_rev.outHistL, s_rev.outCur, oL);
        RevPush(s_rev.outHistR, s_rev.outCur, oR);
        if (++s_rev.cursor == REV_SAMPLES) s_rev.cursor = 0;
    } else {
        RevPush(s_rev.outHistL, s_rev.outCur, 0);
        RevPush(s_rev.outHistR, s_rev.outCur, 0);
    }
    s_rev.outCur = RevNext(s_rev.outCur);
    oL = RevUpsample(s_rev.outHistL);
    oR = RevUpsample(s_rev.outHistR);
    *wetL = (int)(oL * s_revDepth);
    *wetR = (int)(oR * s_revDepth);
}

/* VH_SPU_TRACE=1: per-voice rows to vh_spu_voices_ours.csv + vh_spu_globals_ours.csv, laid out to
 * diff field-for-field against a per-voice hardware capture. Sampled once per rendered block;
 * `block` is a block counter, so align to a hardware trace by elapsed time, not frame number. */
static void SpuTrace(void) {
    static int en = -1;
    static FILE *fv = NULL, *fg = NULL;
    static long blk = 0;
    int i, nActive = 0;
    if (en < 0) en = getenv("VH_SPU_TRACE") ? 1 : 0;
    if (!en) return;
    if (!fv) {
        fv = fopen("vh_spu_voices_ours.csv", "w");
        fg = fopen("vh_spu_globals_ours.csv", "w");
        if (!fv || !fg) { en = 0; return; }
        fprintf(fv, "block,voice,vag,prog,note,step,sampleHz,gainL,gainR,adsrVol,adsrPhase,len,loopS,loopE,loops\n");
        fprintf(fg, "block,revOn,revDepth,masterL,masterR,nActive\n");
    }
    for (i = 0; i < SPU_VOICES; i++) {
        SpuVoice *v = &s_v[i];
        if (!v->active) continue;
        nActive++;
        /* sampleHz: step is 12-frac fixed point, 0x1000 = unity = the VAG's native rate.
         * Hardware's pitch register is the same scale, so these are directly comparable. */
        fprintf(fv, "%ld,%d,%d,%d,%d,%u,%.1f,%.4f,%.4f,%d,%d,%d,%d,%d,%d\n",
                blk, i, v->dbgVag, v->dbgProg, v->dbgNote,
                v->step, 44100.0 * (double)v->step / 4096.0,
                v->gainL, v->gainR, v->adsrLevel, v->adsrPhase,
                v->len, v->loopS, v->loopE, (v->loopE > v->loopS) ? 1 : 0);
    }
    fprintf(fg, "%ld,%d,%.4f,%.4f,%.4f,%d\n", blk, s_revOn, s_revDepth, s_masterL, s_masterR, nActive);
    fflush(fv); fflush(fg);
    blk++;
}

/* Render `frames` stereo samples (interleaved s16) by summing active voices. */
static void SpuRender(short *out, int frames, int profile) {
    int f, i;
#ifdef VH_VITA_FAST_SPU
    InitReverbOffsets();
#ifdef __ARM_NEON
    InitGaussianWeights();
#endif
#endif
    AnalogInit();
    if (profile) SpuTrace();
    int roster[SPU_VOICES], count = 0;
    for (i = 0; i < SPU_VOICES; i++)
        if (s_v[i].active) roster[count++] = i;
    for (f = 0; f < frames; f++) {
        float accL = 0.0f, accR = 0.0f;
        float revSendL = 0.0f, revSendR = 0.0f;  /* only mode-bit2 voices (see SpuVoice.revOn) */
        PcProfileTime sample = profile && (f & 127) == 0 ? PC_PROFILE_START() : 0;
        for (i = 0; i < count; i++) {
            SpuVoice *v = &s_v[roster[i]];
            float s, env;
            if (!v->active) continue;
            PcProfileTime interp = sample ? PC_PROFILE_START() : 0;
            s = SpuVoiceSample(v);
            PC_PROFILE_END(PCP_SPU_INTERP_SAMPLE, interp);
            /* sample-accurate ADSR envelope: level 0..0x7fff scales the sample. */
            if (!SpuAdsrAdvance(v)) { v->active = 0; continue; }
            env = (float)v->adsrLevel / (float)ADSR_MAX;
            float left = s * env * v->gainL, right = s * env * v->gainR;
            accL += left;
            accR += right;
            if (v->revOn) { revSendL += left; revSendR += right; }
            SpuVoiceAdvance(v);
        }
        PC_PROFILE_END(PCP_SPU_VOICE_SAMPLE, sample);
        {
            int dryL = (int)accL, dryR = (int)accR;
            int wetL = 0, wetR = 0;
            float oL, oR;
            /* Only voices whose tone sets VagAtr.mode bit2 feed the reverb -- matching hardware's
             * per-voice EON. Still run RevProcess every sample (even with a zero send) so the
             * tail flushes during silence instead of freezing. */
            if (s_revOn) {
                PcProfileTime reverb = sample ? PC_PROFILE_START() : 0;
                RevProcess((int)revSendL, (int)revSendR, &wetL, &wetR);
                PC_PROFILE_END(PCP_SPU_REVERB_SAMPLE, reverb);
            }
            oL = (float)(dryL + wetL); oR = (float)(dryR + wetR);
            if (s_analogOn) { oL = AnalogCh(oL, 0); oR = AnalogCh(oR, 1); }
            out[f * 2 + 0] = (short)Clamp16((int)(oL * s_masterL));
            out[f * 2 + 1] = (short)Clamp16((int)(oR * s_masterR));
        }
    }
}

static void SpuRenderBlock(short *out, int frames) {
    SpuRender(out, frames, 1);
}

/* ---- sink plumbing (mirror pc_xa.c) ---- */
static void SpuEnsureAl(void) {
    if (s_alReady) return;
    if (!alcGetCurrentContext()) return;      /* SsInit not up yet; retry next service */
    alGenSources(1, &s_source);
    alGenBuffers(SPU_NUM_BUFFERS, s_bufFree);
    s_bufFreeCount = SPU_NUM_BUFFERS;
    s_alReady = 1;
}

static void SpuRecycle(void) {
    ALint processed = 0;
    if (!s_alReady) return;
    /* Reclaim every finished buffer, including after an underrun (a game-thread stall drains the
     * queue and the source goes STOPPED with all buffers processed). Skipping the reclaim when not
     * PLAYING stalls the stream for good. A fresh source reports 0 processed, so this is safe. */
    alGetSourcei(s_source, AL_BUFFERS_PROCESSED, &processed);
    int space = SPU_NUM_BUFFERS - s_bufFreeCount;
    if (processed > space) processed = space;
    if (processed > 0) {
        alSourceUnqueueBuffers(s_source, processed, s_bufFree + s_bufFreeCount);
        s_bufFreeCount += processed;
    }
}

/* Advance the SEQ sequencer by n output samples, interleaved with rendering, so
 * note on/off timing is locked to the audio sample clock instead of the video
 * frame clock (removes frame-jitter / loop-point hiccups). Defined in libsnd.c. */
extern void PC_SeqAdvanceSamples(int n);

static void SpuQueueBlock(ALuint buf, const short *block) {
    PcProfileTime timer = PC_PROFILE_START();
    alBufferData(buf, AL_FORMAT_STEREO16, block,
                 SPU_BLOCK_FRAMES * 2 * (int)sizeof(short), SPU_RATE);
    PC_PROFILE_END(PCP_SPU_BUFFER, timer);
    timer = PC_PROFILE_START();
    alSourceQueueBuffers(s_source, 1, &buf);
    PC_PROFILE_END(PCP_SPU_QUEUE, timer);
}

#ifdef VH_SPU_ASYNC
enum { SPU_SLOT_IDLE, SPU_SLOT_READY, SPU_SLOT_RUNNING, SPU_SLOT_DONE };
static struct {
    SDL_Thread *thread;
    SDL_mutex *mutex;
    SDL_cond *cond;
    int requested, effective, ready, stop, state;
    int threadId, affinity, affinityRc, core;
    int pending;                        /* main thread only */
    ALuint buffer;                      /* OpenAL is main-thread only */
    uint64_t firstSample;
    short pcm[SPU_BLOCK_FRAMES * 2];
    uint64_t renderUs, idleUs, idleStart, lastSample;
    unsigned completed;
} s_spuWorker;
static int s_spuWorkerTried;
static uint64_t s_spuSampleCursor, s_spuFenceUs;
static unsigned s_spuFences, s_spuSubmitted, s_spuSyncBlocks, s_spuUnderruns, s_mcPresents;
static char s_mcOverlay[3][64];

#ifdef VH_MULTICORE_V2
/* One refill owns the sequencer and mixer up to its final sample boundary.
 * Buffers are reserved on the game thread and returned in sample order.
 * Publishing PCM never transfers the OpenAL source or context. */
static struct {
    ALuint buffer[SPU_NUM_BUFFERS];
    short pcm[SPU_NUM_BUFFERS][SPU_BLOCK_FRAMES * 2];
    int count, produced, consumed;
    SDL_threadID owner;
    unsigned refills, peak, sinkLow, sinkSamples;
    uint64_t lastService, maxServiceGap;
} s_refill;
static int s_batchRefill;
static void SpuV2Poll(int wait);

void PC_SpuRefillFence(void) {
    if (s_batchRefill) {
        if (SDL_ThreadID() != s_refill.owner) SpuV2Poll(1);
    } else {
        SpuCommitAsync(1);
    }
}

void PC_SpuFenceSequencer(void) {
    if (s_batchRefill) PC_SpuRefillFence();
}

void PC_SpuPollRefill(void) {
    if (s_batchRefill) SpuV2Poll(0);
}
#endif

static int SpuRequestedMode(void) {
    const char *setting = getenv("VH_THREADS");
    if (!setting || !strcmp(setting, "3")) return 3;
    return !strcmp(setting, "4") ? 4 : 1;
}

#ifdef VH_MULTICORE_V2
int PC_SpuBatchRequested(void) {
    const char *refill = getenv("VH_SPU_REFILL");
    return refill && !strcmp(refill, "batch") && SpuRequestedMode() > 1 &&
           !getenv("VH_SPU_TRACE") && !getenv("VH_SEQ_LOG");
}
#endif

static uint64_t SpuNowUs(void) {
    return (uint64_t)(SDL_GetPerformanceCounter() * (1000000.0 / SDL_GetPerformanceFrequency()));
}

static int SpuWorkerMain(void *unused) {
    (void)unused;
    int effective = 3, affinity = -1, affinityRc = -1, id = -1, core = -1;
#ifdef __vita__
    id = sceKernelGetThreadId();
    if (s_spuWorker.requested == 4) {
        affinityRc = sceKernelChangeThreadCpuAffinityMask(id, 0x80000);
        if (affinityRc >= 0) {
            /* Let the scheduler run the worker under its new mask before
             * accepting fourth-core execution. A mask alone is insufficient. */
            sceKernelDelayThread(1000);
            SceKernelThreadInfo info = {.size = sizeof(info)};
            if (!sceKernelGetThreadInfo(id, &info) &&
                info.currentCpuAffinityMask == 0x80000 && info.currentCpuId == 3)
                effective = 4;
        }
    }
    if (effective != 4) {
        int rc = sceKernelChangeThreadCpuAffinityMask(id, 0x70000);
        if (s_spuWorker.requested != 4) affinityRc = rc;
    }
    SceKernelThreadInfo info = {.size = sizeof(info)};
    affinity = sceKernelGetThreadCpuAffinityMask(id);
    if (!sceKernelGetThreadInfo(id, &info)) core = info.currentCpuId;
    /* Refuse a worker left on an unverified fourth-core-only mask. */
    if (effective != 4 && ((affinity > 0 && (affinity & 0x80000)) || core == 3)) effective = 1;
#endif
    SDL_LockMutex(s_spuWorker.mutex);
#ifdef VH_MULTICORE_V2
    s_refill.owner = SDL_ThreadID();
#endif
    s_spuWorker.threadId = id;
    s_spuWorker.affinity = affinity;
    s_spuWorker.affinityRc = affinityRc;
    s_spuWorker.core = core;
    s_spuWorker.effective = effective;
    s_spuWorker.ready = 1;
    SDL_CondBroadcast(s_spuWorker.cond);
    while (!s_spuWorker.stop && effective != 1) {
        s_spuWorker.idleStart = SpuNowUs();
        while (!s_spuWorker.stop && s_spuWorker.state != SPU_SLOT_READY)
            SDL_CondWait(s_spuWorker.cond, s_spuWorker.mutex);
        s_spuWorker.idleUs += SpuNowUs() - s_spuWorker.idleStart;
        s_spuWorker.idleStart = 0;
        if (s_spuWorker.stop) break;
        uint64_t first = s_spuWorker.firstSample;
        s_spuWorker.state = SPU_SLOT_RUNNING;
#ifdef VH_MULTICORE_V2
        if (s_batchRefill) {
            for (int i = 0; i < s_refill.count; i++) {
                SDL_UnlockMutex(s_spuWorker.mutex);
                uint64_t start = SpuNowUs();
                PC_SeqAdvanceSamples(SPU_BLOCK_FRAMES);
                SpuRender(s_refill.pcm[i], SPU_BLOCK_FRAMES, 0);
                uint64_t elapsed = SpuNowUs() - start;
                SDL_LockMutex(s_spuWorker.mutex);
                s_spuWorker.renderUs += elapsed;
                s_spuWorker.lastSample = first + (i + 1) * SPU_BLOCK_FRAMES;
                s_spuWorker.completed++;
                s_refill.produced++;
                SDL_CondBroadcast(s_spuWorker.cond);
            }
            s_spuWorker.state = SPU_SLOT_DONE;
            continue;
        }
#endif
        SDL_UnlockMutex(s_spuWorker.mutex);
        uint64_t start = SpuNowUs();
        /* Only this thread owns mixer, voice and reverb state until DONE.
         * Main-thread profile counters, OpenAL and the sequencer stay out. */
        SpuRender(s_spuWorker.pcm, SPU_BLOCK_FRAMES, 0);
        uint64_t elapsed = SpuNowUs() - start;
        SDL_LockMutex(s_spuWorker.mutex);
        s_spuWorker.renderUs += elapsed;
        s_spuWorker.lastSample = first + SPU_BLOCK_FRAMES;
        s_spuWorker.completed++;
        s_spuWorker.state = SPU_SLOT_DONE;
        SDL_CondBroadcast(s_spuWorker.cond);
    }
    SDL_UnlockMutex(s_spuWorker.mutex);
    return 0;
}

static int SpuTakeAsync(int wait) {
    if (!s_spuWorker.pending) return 0;
    SDL_LockMutex(s_spuWorker.mutex);
    if (wait && s_spuWorker.state != SPU_SLOT_DONE) {
        uint64_t start = SpuNowUs();
        while (s_spuWorker.state != SPU_SLOT_DONE)
            SDL_CondWait(s_spuWorker.cond, s_spuWorker.mutex);
        s_spuFenceUs += SpuNowUs() - start;
        s_spuFences++;
    }
    int done = s_spuWorker.state == SPU_SLOT_DONE;
    if (done) {
        s_spuWorker.pending = 0;
        s_spuWorker.state = SPU_SLOT_IDLE;
    }
    SDL_UnlockMutex(s_spuWorker.mutex);
    return done;
}

static void SpuCommitAsync(int wait) {
#ifdef VH_MULTICORE_V2
    if (s_batchRefill) {
        SpuV2Poll(wait);
        return;
    }
#endif
    if (SpuTakeAsync(wait)) SpuQueueBlock(s_spuWorker.buffer, s_spuWorker.pcm);
}

void PC_SpuAsyncPoll(void) { SpuCommitAsync(0); }

void PC_SpuAsyncShutdown(void) {
    if (!s_spuWorker.thread) return;
    SpuCommitAsync(1);
    SDL_LockMutex(s_spuWorker.mutex);
    s_spuWorker.stop = 1;
    SDL_CondBroadcast(s_spuWorker.cond);
    SDL_UnlockMutex(s_spuWorker.mutex);
    SDL_WaitThread(s_spuWorker.thread, NULL);
    SDL_DestroyCond(s_spuWorker.cond);
    SDL_DestroyMutex(s_spuWorker.mutex);
    s_spuWorker.thread = NULL;
    s_spuWorker.effective = 1;
#ifdef VH_MULTICORE_V2
    s_batchRefill = 0;
#endif
}

static void SpuStartAsync(void) {
    if (s_spuWorkerTried) return;
    s_spuWorkerTried = 1;
    s_spuWorker.requested = SpuRequestedMode();
    s_spuWorker.effective = 1;
    const char *refill = getenv("VH_SPU_REFILL");
    int synchronous = refill && !strcmp(refill, "sync");
    if (s_spuWorker.requested == 1 || synchronous || getenv("VH_SPU_TRACE")) {
        PC_LOG("[multicore] requested=%d effective=1%s\n", s_spuWorker.requested,
               synchronous ? " (synchronous refill selected)" :
               s_spuWorker.requested == 1 ? "" : " (SPU trace enabled)");
        return;
    }
#ifdef VH_MULTICORE_V2
    s_batchRefill = PC_SpuBatchRequested();
#endif
    s_spuWorker.mutex = SDL_CreateMutex();
    s_spuWorker.cond = SDL_CreateCond();
    if (s_spuWorker.mutex && s_spuWorker.cond)
        s_spuWorker.thread = SDL_CreateThread(SpuWorkerMain, "VH SPU render", NULL);
    if (!s_spuWorker.thread) {
#ifdef VH_MULTICORE_V2
        s_batchRefill = 0;
#endif
        if (s_spuWorker.cond) SDL_DestroyCond(s_spuWorker.cond);
        if (s_spuWorker.mutex) SDL_DestroyMutex(s_spuWorker.mutex);
        PC_LOG("[multicore] requested=%d effective=1 worker creation failed: %s\n",
               s_spuWorker.requested, SDL_GetError());
        return;
    }
    SDL_LockMutex(s_spuWorker.mutex);
    while (!s_spuWorker.ready) SDL_CondWait(s_spuWorker.cond, s_spuWorker.mutex);
    SDL_UnlockMutex(s_spuWorker.mutex);
    PC_LOG("[multicore] requested=%d effective=%d worker=%d affinityWrite=0x%x affinity=0x%x startupCore=%d\n",
           s_spuWorker.requested, s_spuWorker.effective, s_spuWorker.threadId,
           s_spuWorker.affinityRc, s_spuWorker.affinity, s_spuWorker.core);
    if (s_spuWorker.effective == 1 || atexit(PC_SpuAsyncShutdown) != 0) PC_SpuAsyncShutdown();
#ifdef VH_MULTICORE_V2
    PC_LOG("[spu-refill] mode=%s slots=%d\n",
           s_batchRefill ? "batch" : s_spuWorker.thread ? "tail" : "sync",
           s_batchRefill ? SPU_NUM_BUFFERS : s_spuWorker.thread != NULL);
#endif
}

#ifdef VH_MULTICORE_V2
static void SpuDispatchRefill(void) {
    if (!s_bufFreeCount) return;
    SDL_LockMutex(s_spuWorker.mutex);
    s_refill.count = s_bufFreeCount;
    s_refill.produced = s_refill.consumed = 0;
    for (int i = 0; i < s_refill.count; i++)
        s_refill.buffer[i] = s_bufFree[--s_bufFreeCount];
    s_spuWorker.firstSample = s_spuSampleCursor;
    s_spuSampleCursor += s_refill.count * SPU_BLOCK_FRAMES;
    s_spuSubmitted += s_refill.count;
    s_refill.refills++;
    if (s_refill.peak < (unsigned)s_refill.count) s_refill.peak = s_refill.count;
    s_spuWorker.pending = 1;
    s_spuWorker.state = SPU_SLOT_READY;
    SDL_CondSignal(s_spuWorker.cond);
    SDL_UnlockMutex(s_spuWorker.mutex);
}

/* Count freshly queued recovery buffers separately from the drained ones.
 * OpenAL implementations can report buffers on a stopped source as processed. */
static int s_refillRecovering, s_refillRestartBuffers;

static void SpuCheckRefillSink(void) {
    ALint state = 0;
    alGetSourcei(s_source, AL_SOURCE_STATE, &state);
    if (state != AL_PLAYING && !s_refillRecovering) {
        if (s_started && state == AL_STOPPED) s_spuUnderruns++;
        SpuRecycle();
        s_refillRecovering = 1;
    }
}

static void SpuV2Poll(int wait) {
    if (!s_spuWorker.pending) return;
    for (;;) {
        SDL_LockMutex(s_spuWorker.mutex);
        if (wait && s_refill.consumed == s_refill.produced) {
            uint64_t start = SpuNowUs();
            while (s_refill.consumed == s_refill.produced)
                SDL_CondWait(s_spuWorker.cond, s_spuWorker.mutex);
            s_spuFenceUs += SpuNowUs() - start;
            s_spuFences++;
        }
        int first = s_refill.consumed, end = s_refill.produced;
        s_refill.consumed = end;
        int done = s_spuWorker.state == SPU_SLOT_DONE;
        if (done) {
            s_spuWorker.pending = 0;
            s_spuWorker.state = SPU_SLOT_IDLE;
        }
        SDL_UnlockMutex(s_spuWorker.mutex);
        for (int i = first; i < end; i++) {
            SpuCheckRefillSink();
            SpuQueueBlock(s_refill.buffer[i], s_refill.pcm[i]);
            if (s_refillRecovering && ++s_refillRestartBuffers >= 2) {
                alSourcePlay(s_source);
                s_started = 1;
                s_refillRecovering = s_refillRestartBuffers = 0;
            }
        }
        if (!wait || done) return;
    }
}
#endif

static void SpuDispatch(ALuint buffer, uint64_t firstSample) {
    SDL_LockMutex(s_spuWorker.mutex);
    s_spuWorker.buffer = buffer;
    s_spuWorker.firstSample = firstSample;
    s_spuWorker.pending = 1;
    s_spuWorker.state = SPU_SLOT_READY;
    s_spuSubmitted++;
    SDL_CondBroadcast(s_spuWorker.cond);
    SDL_UnlockMutex(s_spuWorker.mutex);
}

void PC_MulticorePresented(void) {
    s_mcPresents++;
    PC_SpuAsyncPoll();
}

const char *PC_MulticoreOverlay(unsigned row) {
#ifdef VH_VITA_RELEASE
    extern int g_vhReleaseMulticoreOsd;
    int enabled = g_vhReleaseMulticoreOsd;
#else
    static int enabled = -1;
    if (enabled < 0) {
        const char *setting = getenv("VH_MULTICORE_OSD");
        enabled = setting && !strcmp(setting, "1");
    }
#endif
    return enabled && row < 3 && s_mcOverlay[row][0] ? s_mcOverlay[row] : NULL;
}

void PC_MulticoreReport(unsigned frames, double frameMs, double gpuWaitMs, double limiterMs) {
    static uint64_t previousReport, prevWork, prevIdle, prevFence;
    static unsigned prevSubmit, prevSync, prevStalls, prevUnderruns;
    uint64_t now = SpuNowUs(), elapsed = previousReport ? now - previousReport : 0;
    uint64_t work = 0, idle = 0, lastSample = 0;
    unsigned completed = 0, depth = 0, capacity = 1;
#ifdef VH_MULTICORE_V2
    unsigned pcmReady = 0;
#endif
    int cores[4] = {-1, -1, -1, -1}, core = s_spuWorker.thread ? s_spuWorker.core : -1;
    int arm = 0, gpu = 0;
    if (s_spuWorker.thread) {
        SDL_LockMutex(s_spuWorker.mutex);
        work = s_spuWorker.renderUs;
        idle = s_spuWorker.idleUs;
        if (s_spuWorker.idleStart) idle += SpuNowUs() - s_spuWorker.idleStart;
        lastSample = s_spuWorker.lastSample;
        completed = s_spuWorker.completed;
        depth = s_spuWorker.pending;
#ifdef VH_MULTICORE_V2
        if (s_batchRefill) {
            capacity = SPU_NUM_BUFFERS;
            depth = s_spuWorker.pending ? s_refill.count - s_refill.consumed : 0;
            pcmReady = s_spuWorker.pending ? s_refill.produced - s_refill.consumed : 0;
        }
#endif
        SDL_UnlockMutex(s_spuWorker.mutex);
    }
#ifdef __vita__
    static uint64_t lastCoreIdle[4], lastMainRun, lastWorkerRun, lastLoggerRun;
    SceKernelSystemInfo system = {.size = sizeof(system)};
    if (!sceKernelGetSystemInfo(&system)) {
        for (unsigned i = 0; i < 4; i++) {
            uint64_t next = system.cpuInfo[i].idleClock;
            if (elapsed && next >= lastCoreIdle[i] &&
                (system.activeCpuMask & ((1u << i) | (0x10000u << i)))) {
                uint64_t idleDelta = next - lastCoreIdle[i];
                if (idleDelta <= elapsed + elapsed / 10)
                    cores[i] = 100 - (int)(100 * (idleDelta < elapsed ? idleDelta : elapsed) / elapsed);
            }
            lastCoreIdle[i] = next;
        }
    }
    SceKernelThreadInfo mainInfo = {.size = sizeof(mainInfo)}, worker = {.size = sizeof(worker)};
    int mainOk = !sceKernelGetThreadInfo(sceKernelGetThreadId(), &mainInfo);
    int workerOk = s_spuWorker.thread && !sceKernelGetThreadInfo(s_spuWorker.threadId, &worker);
    if (workerOk) core = worker.lastExecutedCpuId;
    PC_LOG("[thread-kernel] mainOk=%d mask=0x%x lastCore=%d runDelta=%llu "
           "spuOk=%d mask=0x%x lastCore=%d runDelta=%llu\n",
           mainOk, mainInfo.currentCpuAffinityMask, mainInfo.lastExecutedCpuId,
           (unsigned long long)(mainOk && lastMainRun ? mainInfo.runClocks - lastMainRun : 0),
           workerOk, worker.currentCpuAffinityMask, worker.lastExecutedCpuId,
           (unsigned long long)(workerOk && lastWorkerRun ? worker.runClocks - lastWorkerRun : 0));
    if (mainOk) lastMainRun = mainInfo.runClocks;
    if (workerOk) lastWorkerRun = worker.runClocks;
    int logThread = PC_VitaLogThreadId();
    SceKernelThreadInfo logger = {.size = sizeof(logger)};
    if (logThread > 0 && !sceKernelGetThreadInfo(logThread, &logger)) {
        PC_LOG("[thread-logger] mask=0x%x lastCore=%d runDelta=%llu\n",
               logger.currentCpuAffinityMask, logger.lastExecutedCpuId,
               (unsigned long long)(lastLoggerRun ? logger.runClocks - lastLoggerRun : 0));
        lastLoggerRun = logger.runClocks;
    }
    arm = scePowerGetArmClockFrequency();
    gpu = scePowerGetGpuClockFrequency();
#endif
    double simHz = elapsed ? 1000000.0 * frames / elapsed : 0.0;
    double presentHz = elapsed ? 1000000.0 * s_mcPresents / elapsed : 0.0;
    unsigned underruns = s_spuUnderruns - prevUnderruns;
    unsigned stallCount = s_spuFences - prevStalls;
    unsigned requested = s_spuWorker.requested ? s_spuWorker.requested : SpuRequestedMode();
    unsigned effective = s_spuWorker.effective ? s_spuWorker.effective : 1;
    PC_LOG("[multicore] mode=%u/%u coreBusy=%d/%d/%d/%d cpu=%d gpu=%d simHz=%.2f presentHz=%.2f "
           "frameMs=%.2f gpuWaitMs=%.2f limiterMs=%.2f windowUs=%llu\n",
           requested, effective, cores[0], cores[1], cores[2], cores[3], arm, gpu,
           simHz, presentHz, frameMs, gpuWaitMs, limiterMs, (unsigned long long)elapsed);
    unsigned asyncBlocks = s_spuSubmitted - prevSubmit, syncBlocks = s_spuSyncBlocks - prevSync;
    PC_LOG("[spu-worker] lastCore=%d queue=%u/%u submitted=%u doneTotal=%u syncBlocks=%u "
           "workerUs=%llu idleUs=%llu fenceUs=%llu fenceStalls=%u underruns=%u sampleEnd=%llu\n",
           core, depth, capacity, asyncBlocks, completed, syncBlocks,
           (unsigned long long)(work - prevWork), (unsigned long long)(idle - prevIdle),
           (unsigned long long)(s_spuFenceUs - prevFence), stallCount, underruns, (unsigned long long)lastSample);
#ifdef VH_MULTICORE_V2
    static unsigned prevComplete, prevRefills;
    unsigned mixedAsync = completed - prevComplete, mixed = mixedAsync + syncBlocks;
    PC_LOG("[spu-refill] asyncBlocks=%u syncBlocks=%u offloadPct=%.1f refills=%u outstandingPeak=%u "
           "pcmReady=%u sinkLowAtService=%u maxServiceGapUs=%llu\n",
           mixedAsync, syncBlocks, mixed ? 100.0 * mixedAsync / mixed : 0.0, s_refill.refills - prevRefills,
           s_refill.peak, pcmReady, s_refill.sinkLow, (unsigned long long)s_refill.maxServiceGap);
    prevComplete = completed;
    prevRefills = s_refill.refills;
    s_refill.peak = s_refill.sinkSamples = 0;
    s_refill.maxServiceGap = 0;
#endif
    snprintf(s_mcOverlay[0], sizeof(s_mcOverlay[0]), "MODE %u/%u CORES %d %d %d %d CPU %d GPU %d",
             requested, effective, cores[0], cores[1], cores[2], cores[3], arm, gpu);
    snprintf(s_mcOverlay[1], sizeof(s_mcOverlay[1]), "SPU C%d Q%u WORK %.0f IDLE %.0f WAIT %.1f UND %u",
             core, depth, (work - prevWork) / 1000.0, (idle - prevIdle) / 1000.0,
             (s_spuFenceUs - prevFence) / 1000.0, underruns);
    snprintf(s_mcOverlay[2], sizeof(s_mcOverlay[2]), "SIM %.1f PRESENT %.1f MAIN %.1f GXM %.1f",
             simHz, presentHz, frameMs, gpuWaitMs);
    previousReport = now;
    prevWork = work; prevIdle = idle; prevFence = s_spuFenceUs;
    prevSubmit = s_spuSubmitted; prevSync = s_spuSyncBlocks;
    prevStalls = s_spuFences; prevUnderruns = s_spuUnderruns;
    s_mcPresents = 0;
}
#endif

/* Per-VSync top-up (from PC_SeqTick): keep the queue full, rendering silence when idle so the
 * stream never underruns. Each block is preceded by advancing the sequencer by exactly that
 * block's worth of samples, so the audio is the master clock. */
void PC_SpuService(void) {
    static short block[SPU_BLOCK_FRAMES * 2];
#ifdef VH_SPU_ASYNC
    SpuCommitAsync(1);
#endif
    PcProfileTime timer = PC_PROFILE_START();
    SpuEnsureAl();
#ifdef VH_MULTICORE_V2
    if (s_alReady && !(s_batchRefill && s_refillRecovering)) SpuRecycle();
#else
    if (s_alReady) SpuRecycle();
#endif
    PC_PROFILE_END(PCP_SPU_QUEUE, timer);
    if (!s_alReady) return;
#ifdef VH_SPU_ASYNC
    SpuStartAsync();
#ifdef VH_MULTICORE_V2
    if (s_batchRefill) {
        uint64_t now = SpuNowUs();
        uint64_t gap = s_refill.lastService ? now - s_refill.lastService : 0;
        s_refill.lastService = now;
        if (gap > s_refill.maxServiceGap) s_refill.maxServiceGap = gap;
        SpuCheckRefillSink();
        unsigned queued = SPU_NUM_BUFFERS - s_bufFreeCount;
        if (!s_refill.sinkSamples || queued < s_refill.sinkLow) s_refill.sinkLow = queued;
        s_refill.sinkSamples++;
        SpuDispatchRefill();
        return;
    }
#endif
    ALint playing = 0;
    alGetSourcei(s_source, AL_SOURCE_STATE, &playing);
    if (s_started && playing == AL_STOPPED) s_spuUnderruns++;
#endif
    while (s_bufFreeCount > 0) {
        ALuint buf = s_bufFree[--s_bufFreeCount];
        timer = PC_PROFILE_START();
        PC_SeqAdvanceSamples(SPU_BLOCK_FRAMES);
        PC_PROFILE_END(PCP_SPU_SEQ, timer);
#ifdef VH_SPU_ASYNC
        uint64_t firstSample = s_spuSampleCursor;
        s_spuSampleCursor += SPU_BLOCK_FRAMES;
        /* The last refill block has no subsequent sequencer dependency.
         * Keep priming and underrun recovery synchronous. */
        if (s_spuWorker.thread && s_spuWorker.effective > 1 && playing == AL_PLAYING && s_bufFreeCount == 0) {
            ALint queued = 0, processed = 0;
            alGetSourcei(s_source, AL_BUFFERS_QUEUED, &queued);
            alGetSourcei(s_source, AL_BUFFERS_PROCESSED, &processed);
            if (queued - processed >= 2) {
                SpuDispatch(buf, firstSample);
                break;
            }
        }
        s_spuSyncBlocks++;
#endif
        timer = PC_PROFILE_START();
        SpuRenderBlock(block, SPU_BLOCK_FRAMES);
        PC_PROFILE_END(PCP_SPU_MIX, timer);
        SpuQueueBlock(buf, block);
    }
    /* (Re)start whenever the source isn't playing but the queue is primed -- covers both the
     * initial start and recovery from an underrun (the queue was just refilled above). */
    {
        timer = PC_PROFILE_START();
        ALint state = 0, queued = 0;
        alGetSourcei(s_source, AL_SOURCE_STATE, &state);
        if (state != AL_PLAYING) {
            alGetSourcei(s_source, AL_BUFFERS_QUEUED, &queued);
            if (queued >= 2) { alSourcePlay(s_source); s_started = 1; }
        }
        PC_PROFILE_END(PCP_SPU_QUEUE, timer);
    }
}

#ifdef VH_VITA_RC1
void PC_SpuMenuPause(int paused) {
    static int resume;
    if (!s_source) return;
    if (paused) {
        ALint state = 0;
        alGetSourcei(s_source, AL_SOURCE_STATE, &state);
        resume = state == AL_PLAYING;
        if (resume) alSourcePause(s_source);
    } else if (resume) {
        alSourcePlay(s_source);
        resume = 0;
    }
}
#endif
