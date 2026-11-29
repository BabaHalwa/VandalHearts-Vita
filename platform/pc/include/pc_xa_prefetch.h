#ifndef VH_PC_XA_PREFETCH_H
#define VH_PC_XA_PREFETCH_H

void PC_XaPrefetchMount(const char *path);
void PC_XaPrefetchHint(int lba);
int PC_XaPrefetchCopy(int lba, void *sector);
void PC_XaPrefetchReport(void);

#endif
