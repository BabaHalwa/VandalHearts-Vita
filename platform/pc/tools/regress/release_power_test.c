#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pc_release_settings.h"
#include <psp2/power.h>

int g_pcProfileSetting, g_camInvertX, g_camInvertY, g_btnLabels, g_vitaGpuSchedule;
static int cpu, gpu, bus, xbar, writes, cpuRequests[8], cpuRequestCount;
static int reject500 = 1, hide500, rejectXbar, failSave;
static char saved[16];

void PC_VitaLog(const char *format, ...) { (void)format; }
int PC_ReleaseSaveBatch(const char *const *keys, const char *const *values, int count) {
    if (failSave) return 0;
    for (int i = 0; i < count; ++i)
        if (!strcmp(keys[i], "VH_POWER_PROFILE")) snprintf(saved, sizeof(saved), "%s", values[i]);
    return 1;
}

int scePowerGetArmClockFrequency(void) { return hide500 && cpu == 500 ? 444 : cpu; }
int scePowerGetGpuClockFrequency(void) { return gpu; }
int scePowerGetBusClockFrequency(void) { return bus; }
int scePowerGetGpuXbarClockFrequency(void) { return xbar; }
int scePowerSetArmClockFrequency(int mhz) {
    writes++;
    assert(cpuRequestCount < (int)(sizeof(cpuRequests) / sizeof(cpuRequests[0])));
    cpuRequests[cpuRequestCount++] = mhz;
    if (mhz == 500 && reject500) return -1;
    cpu = mhz;
    return 0;
}
int scePowerSetGpuClockFrequency(int mhz) { writes++; gpu = mhz; return 0; }
int scePowerSetBusClockFrequency(int mhz) { writes++; bus = mhz; return 0; }
int scePowerSetGpuXbarClockFrequency(int mhz) {
    writes++;
    if (rejectXbar) return -1;
    xbar = mhz;
    return 0;
}

int main(void) {
    PC_ReleaseSettingBoot();
    int row = 0;
    while (row < PC_ReleaseSettingCount() && strcmp(pcReleaseSettings[row].key, "VH_POWER_PROFILE")) row++;
    assert(row < PC_ReleaseSettingCount());
    assert(writes == 4 && cpu == 444 && gpu == 222 && bus == 222 && xbar == 166);
    assert(PC_ReleaseSettingWrite(row, 1) && !strcmp(saved, "battery"));
    assert(writes == 8 && cpu == 333 && gpu == 111 && bus == 222 && xbar == 111);
    assert(PC_ReleaseSettingWrite(row, 3) && !strcmp(saved, "maximum"));
    assert(writes == 13 && cpu == 444 && strstr(PC_ReleasePowerLine(), "500 fallback"));
    assert(cpuRequests[2] == 500 && cpuRequests[3] == 444);
    assert(PC_ReleaseSettingWrite(row, 0) && !strcmp(saved, "system"));
    assert(writes == 13);
    cpu = 500;                         /* external profile changes a clock */
    PC_ReleasePowerRead();
    assert(writes == 13 && strstr(PC_ReleasePowerLine(), "CPU 500"));
    failSave = 1;
    assert(!PC_ReleaseSettingWrite(row, 3) && writes == 13);
    failSave = reject500 = 0;
    assert(PC_ReleaseSettingWrite(row, 3) && writes == 17 && cpu == 500);
    assert(!strstr(PC_ReleasePowerLine(), "fallback"));
    assert(PC_ReleaseSettingWrite(row, 0) && writes == 17);
    hide500 = rejectXbar = 1;
    assert(PC_ReleaseSettingWrite(row, 3) && writes == 22 && cpu == 444);
    assert(strstr(PC_ReleasePowerLine(), "set failed"));
    assert(cpuRequests[5] == 500 && cpuRequests[6] == 444);
    gpu = -1;
    PC_ReleasePowerRead();
    assert(strstr(PC_ReleasePowerLine(), "GPU ?") && writes == 22);
    puts("Vita power profiles, effective clock readback, 500 MHz fallback, and zero system-managed writes PASS");
}
