#ifndef VH_PC_PROFILE_H
#define VH_PC_PROFILE_H

/* Measurements are main-thread only. Nested buckets are explicitly identified in the report. */
#ifdef VH_FRAME_PROFILE
#include <stdint.h>
typedef uint64_t PcProfileTime;
typedef enum {
    PCP_DRAW, PCP_RASTER, PCP_VRAM, PCP_CONVERT, PCP_UPLOAD, PCP_PRESENT, PCP_PACING, PCP_DELAY,
    PCP_AUDIO, PCP_SECTOR_READ, PCP_MDEC_DECODE, PCP_MDEC_COLOR,
    PCP_GXM_SUBMIT, PCP_GXM_SYNC, PCP_GXM_UPLOAD, PCP_GXM_READBACK,
    PCP_GXM_BLEND_SUBMIT, PCP_GXM_TRANSLUCENT,
    PCP_SUBMIT, PCP_GTE, PCP_TEXTURE, PCP_BLEND, PCP_LOGIC, PCP_MASK_EFFECT, PCP_AVPLAYER,
    PCP_SPU_MIX, PCP_SPU_VOICE_SAMPLE, PCP_SPU_INTERP_SAMPLE, PCP_SPU_REVERB_SAMPLE,
    PCP_SPU_SEQ, PCP_SPU_QUEUE, PCP_SPU_BUFFER, PCP_XA_DECODE, PCP_XA_IO,
    PCP_XA_QUEUE, PCP_XA_BUFFER, PCP_XA_PUMP, PCP_GXM_SEED, PCP_GXM_PATCH, PCP_GXM_ATLAS,
    PCP_OT_DECODE, PCP_OT_STAGE, PCP_GXM_ACQUIRE, PCP_GXM_QUEUE, PCP_GXM_END_SCENE, PCP_GXM_FINISH,
    PCP_GXM_HIRES, PCP_GXM_HIRES_PATCH,
    PCP_GXM_DRAW_CORE, PCP_GXM_WIDE, PCP_GXM_COMPOSE, PCP_GXM_ATLAS_LOOKUP,
    PCP_COUNT
} PcProfilePhase;
extern int g_pcProfile;
extern int g_pcProfileSetting;
PcProfileTime PC_ProfileNow(void);
PcProfileTime PC_ProfileBeginFrame(void);
void PC_ProfileInit(void);
#ifdef VH_VITA_DIAGNOSTICS
const char *PC_ProfileSlowOverlay(void);
extern int g_pcAudioBypass;
#endif
void PC_ProfileAdd(PcProfilePhase phase, PcProfileTime start);
void PC_ProfileFrame(PcProfileTime start, int movie);
#define PC_PROFILE_START() (g_pcProfile ? PC_ProfileNow() : 0)
#define PC_PROFILE_DETAIL() (g_pcProfile == 2)
#define PC_PROFILE_END(phase, start) do { if (start) PC_ProfileAdd(phase, start); } while (0)
#else
typedef unsigned int PcProfileTime;
#define PC_ProfileInit() ((void)0)
#define PC_ProfileBeginFrame() 0
#define PC_PROFILE_START() 0
#define PC_PROFILE_DETAIL() 0
#define PC_PROFILE_END(phase, start) ((void)(start))
#define PC_ProfileFrame(start, movie) ((void)(start), (void)(movie))
#endif

#endif
