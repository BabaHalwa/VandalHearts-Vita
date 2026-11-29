#ifndef VH_PC_VITA_WIDE_H
#define VH_PC_VITA_WIDE_H

#if defined(VH_VITA_WIDESCREEN) || defined(VH_WIDE_VALIDATE)
typedef struct {
    unsigned scope;
    const char *reason;
    const char *scene;
} PcWideFrame;
PcWideFrame PC_WideTakeFrame(void);
const char *PC_WidePolicyName(void);
void PC_VitaWideAddWorldPrim(void *bucket, void *packet);
void PC_VitaWideAddPanoramaPrim(void *bucket, void *packet);
void PC_VitaWideAddFadePrim(void *bucket, void *packet);
void PC_VitaAddPortraitPrim(void *bucket, void *packet);
int PC_WideEffectsEnabled(void);
#endif
#ifdef VH_VITA_WIDESCREEN
extern int g_vitaWideSetting;
const char *PC_VitaWideOverlay(void);
void PC_VitaWidePresentBlocked(const char *reason);
void PC_VitaWideReport(void);
#endif

#endif
