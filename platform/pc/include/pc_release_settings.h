#ifndef VH_PC_RELEASE_SETTINGS_H
#define VH_PC_RELEASE_SETTINGS_H

enum { VH_GRAPHICS, VH_PERFORMANCE, VH_MOVIES, VH_ADVANCED, VH_DIAGNOSTICS, VH_CONTROLS, VH_SETTING_GROUPS };
typedef struct {
    const char *key, *label, *help, *choices;
    int group, defaults, maximum, restart;
} PcReleaseSetting;

extern const PcReleaseSetting pcReleaseSettings[];
int PC_ReleaseSettingCount(void);
int PC_ReleaseSettingParse(const char *key, const char *value);
void PC_ReleaseSettingBoot(void);
int PC_ReleaseSettingValue(int row);
int PC_ReleaseSettingPending(int row);
int PC_ReleaseSettingVisible(int row);
int PC_ReleaseSettingStep(int row, int value, int direction);
int PC_ReleaseSettingWrite(int row, int value);
int PC_ReleaseSettingsReset(void);
void PC_ReleasePowerRead(void);
const char *PC_ReleasePowerLine(void);
int PC_ReleaseSaveBatch(const char *const *keys, const char *const *values, int count);
const char *PC_ReleaseSettingText(int row, int value);
extern int g_vhReleaseVerbose, g_vhReleaseFPS;
extern int g_vhReleaseWideOsd, g_vhReleaseMulticoreOsd;
int PC_ReleaseOptionsTick(int movie);
#ifdef VH_VITA_RC1
int PC_ReleaseDrawMenu(void);
unsigned PC_ReleaseMenuRevision(void);
void PC_ReleaseMenuEnd(void);
#ifdef VH_VITA_RC2
void PC_ReleasePortCredit(void);
void PC_ReleaseSuppressCreditSkip(void);
#endif
#else
void PC_ReleaseDrawMenu(void);
#endif
#endif
