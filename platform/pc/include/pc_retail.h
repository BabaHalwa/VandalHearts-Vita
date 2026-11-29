#ifndef PC_RETAIL_H
#define PC_RETAIL_H

#include <stddef.h>
#include <stdint.h>

/* Byte-exact USA PS-X EXE layout. The file includes a 2048-byte header. */
#define PC_RETAIL_LOAD_ADDR UINT32_C(0x80010000)
#define PC_RETAIL_LOAD_BYTES UINT32_C(0x1e7000)
#define PC_RETAIL_SECTOR_BYTES 2048u
#define PC_RETAIL_FONT_BYTES (209u * 30u)

typedef void (*PC_RetailProgress)(const char *stage, unsigned percent);
const char *PC_RetailLoad(const char *discPath, const char *dataDir, PC_RetailProgress progress);
int PC_RetailCopy(void *target, size_t size, uint32_t address);
unsigned char *PC_RetailAt(uint32_t address, size_t size);
int PC_RetailReadWord(uint32_t address, uint32_t *word);
int PC_RetailInitStatic(void);       /* definitions and copy plan generated from the link probe */
int PC_RetailInitTables(void);       /* relocates native pointers and initializes explicit assets */
void PC_RetailResetTables(void);    /* discards any partial pointer tables after setup failure */

#endif
