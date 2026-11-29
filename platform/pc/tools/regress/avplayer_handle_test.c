#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pc_avplayer_handle.h"

static int32_t MockAvPlayerInit(uint32_t returnedBits) {
    int32_t handle;
    memcpy(&handle, &returnedBits, sizeof(handle));
    return handle;
}

int main(void) {
    const int32_t logo = MockAvPlayerInit(UINT32_C(0x81b59200));
    const int32_t title = MockAvPlayerInit(UINT32_C(0x81ba4260));
    assert(logo < 0 && title < 0);
    assert(PC_AvPlayerHandleValid((uint32_t)logo));
    assert(PC_AvPlayerHandleValid((uint32_t)title));
    assert(PC_AvPlayerHandleValid(1));
    assert(PC_AvPlayerHandleValid(UINT32_C(0xcffffffc)));
    assert(!PC_AvPlayerHandleValid(0));
    assert(!PC_AvPlayerHandleValid(UINT32_MAX));
    assert(!PC_AvPlayerHandleValid(UINT32_C(0x806a0001)));
    assert(!PC_AvPlayerHandleValid(UINT32_C(0x806a0003)));
    assert(!PC_AvPlayerHandleValid(UINT32_C(0x806a0004)));
    assert(!PC_AvPlayerHandleValid(UINT32_C(0x81b59201)));
    assert(!PC_AvPlayerHandleValid(UINT32_C(0xd0000000)));
    puts("AVPlayer high-bit handles and error classification PASS");
    return 0;
}
