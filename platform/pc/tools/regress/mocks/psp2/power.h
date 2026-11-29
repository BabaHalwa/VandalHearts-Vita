#ifndef VH_REGRESS_PSP2_POWER_H
#define VH_REGRESS_PSP2_POWER_H
int scePowerGetArmClockFrequency(void);
int scePowerGetGpuClockFrequency(void);
int scePowerGetBusClockFrequency(void);
int scePowerGetGpuXbarClockFrequency(void);
int scePowerSetArmClockFrequency(int frequency);
int scePowerSetGpuClockFrequency(int frequency);
int scePowerSetBusClockFrequency(int frequency);
int scePowerSetGpuXbarClockFrequency(int frequency);
#endif
