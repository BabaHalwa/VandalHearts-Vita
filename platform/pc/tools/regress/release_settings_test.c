#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc_release_settings.h"

int g_pcProfileSetting, g_camInvertX, g_camInvertY, g_btnLabels, g_vitaGpuSchedule;
extern void PC_LoadIniConfig(void);

static int Row(const char *key) {
    for (int i = 0; i < PC_ReleaseSettingCount(); ++i)
        if (!strcmp(pcReleaseSettings[i].key, key)) return i;
    abort();
}

static void Read(const char *path, char *bytes, size_t capacity) {
    FILE *f = fopen(path, "r");
    assert(f);
    size_t size = fread(bytes, 1, capacity - 1, f);
    assert(feof(f) && fclose(f) == 0);
    bytes[size] = '\0';
}

static void CheckDefaults(const char *bytes) {
    for (int i = 0; i < PC_ReleaseSettingCount(); ++i) {
        const PcReleaseSetting *setting = &pcReleaseSettings[i];
        const char *value = PC_ReleaseSettingText(i, setting->defaults);
        char entry[128];
        snprintf(entry, sizeof(entry), "\n%s=%s\n", setting->key, value);
        assert(strstr(bytes, entry));
        assert(PC_ReleaseSettingValue(i) == setting->defaults);
    }
}

int main(int argc, char **argv) {
    assert(argc == 3);
    char path[4096], bytes[8192];
    snprintf(path, sizeof(path), "%s/vandalhearts.ini", argv[1]);
    assert(setenv("VH_DEPLOY_DIR", argv[1], 1) == 0);
    PC_LoadIniConfig();
    Read(argv[2], bytes, sizeof(bytes));
    CheckDefaults(bytes);
    assert(!strcmp(getenv("VH_THREADS"), "4") && !strcmp(getenv("VH_INTERNAL_SCALE"), "1"));
    assert(!strcmp(getenv("VH_POWER_PROFILE"), "performance"));
    assert(!g_vhReleaseFPS && !g_vhReleaseVerbose && !g_vhReleaseWideOsd && !g_vhReleaseMulticoreOsd);
    for (int i = 0; i < PC_ReleaseSettingCount(); ++i) unsetenv(pcReleaseSettings[i].key);
    FILE *f = fopen(path, "w");
    assert(f);
    fputs("[manual]\nVH_ASPECT=oops\nVH_THREADS=12\nVH_ATLAS_ENTRY_LIMIT=1025\n"
          "VH_VERBOSE=0\nVH_VERBOSE=1\nVH_CAM_INVERT_X=1\nVH_POWER_PROFILE=system\nUSER_UNKNOWN=keep ; note\n", f);
    assert(fclose(f) == 0);
    PC_LoadIniConfig();
    assert(!strcmp(getenv("VH_ASPECT"), "16:9") && !strcmp(getenv("VH_THREADS"), "4"));
    assert(!strcmp(getenv("VH_ATLAS_ENTRY_LIMIT"), "1024"));
    assert(g_camInvertX == 1 && !g_vhReleaseVerbose);
    assert(!strcmp(getenv("VH_POWER_PROFILE"), "system"));
    int row = Row("VH_ASPECT");
    assert(PC_ReleaseSettingWrite(row, 0) && PC_ReleaseSettingPending(row));
    assert(!strcmp(getenv("VH_ASPECT"), "16:9"));
    assert(!PC_ReleaseSettingWrite(Row("VH_ATLAS_ENTRY_LIMIT"), 1025));
    assert(PC_ReleaseSettingWrite(Row("VH_VERBOSE"), 1) && g_vhReleaseVerbose);
    assert(PC_ReleaseSettingWrite(Row("VH_VITA_H264"), 0) && !strcmp(getenv("VH_VITA_H264"), "0"));
    assert(PC_ReleaseSettingsReset());
    assert(!PC_ReleaseSettingPending(row) && !g_vhReleaseVerbose && !g_camInvertX);
    assert(!strcmp(getenv("VH_VITA_H264"), "1"));
    assert(PC_ReleaseSettingParse("VH_GXM_SCHEDULE", "0"));
    assert(!PC_ReleaseSettingParse("VH_ATLAS_ENTRY_LIMIT", "64extra"));
    Read(path, bytes, sizeof(bytes));
    CheckDefaults(bytes);
    assert(strstr(bytes, "USER_UNKNOWN=keep ; note") && strstr(bytes, "VH_ASPECT=16:9"));
    assert(strstr(bytes, "VH_VERBOSE=0") && !strstr(bytes, "VH_VERBOSE=1"));
    puts("Beta defaults, invalid values, INI preservation, live/deferred updates and atomic reset PASS");
    return 0;
}
