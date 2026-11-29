#ifndef VH_PC_AVPLAYER_HANDLE_H
#define VH_PC_AVPLAYER_HANDLE_H

#include <stdint.h>

/* VitaSDK's signed return type also carries native heap addresses.
 * Allow positive opaque IDs and aligned pointers in Vita user RAM.
 * The 0x80xxxxxx error space and null/-1 are outside these cases. */
static inline int PC_AvPlayerHandleValid(uint32_t bits) {
    return (bits != 0 && bits < UINT32_C(0x80000000)) ||
           (bits >= UINT32_C(0x81000000) && bits < UINT32_C(0xd0000000) &&
            (bits & 3) == 0);
}

#endif
