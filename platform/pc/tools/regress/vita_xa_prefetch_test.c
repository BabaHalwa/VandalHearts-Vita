#include "pc_xa_prefetch.h"
#include <SDL2/SDL.h>
#include <assert.h>
#include <stdio.h>

static unsigned char ByteAt(int lba, int byte) {
    return (unsigned char)(lba * 37 + byte * 13);
}

static void CheckSector(int lba) {
    unsigned char sector[2352];
    int hit = 0;
    for (unsigned i = 0; i < 500 && !hit; i++) {
        hit = PC_XaPrefetchCopy(lba, sector);
        if (!hit) SDL_Delay(1);
    }
    assert(hit);
    for (int i = 0; i < (int)sizeof(sector); i++) assert(sector[i] == ByteAt(lba, i));
}

int main(int argc, char **argv) {
    assert(argc == 2 && SDL_Init(SDL_INIT_TIMER) == 0);
    FILE *file = fopen(argv[1], "wb");
    assert(file);
    unsigned char sector[2352];
    for (int lba = 0; lba < 96; lba++) {
        for (int i = 0; i < (int)sizeof(sector); i++) sector[i] = ByteAt(lba, i);
        assert(fwrite(sector, 1, sizeof(sector), file) == sizeof(sector));
    }
    assert(fclose(file) == 0);
    SDL_setenv("VH_XA_PREFETCH", "1", 1);
    SDL_setenv("VH_THREADS", "1", 1);
    PC_XaPrefetchMount(argv[1]);
    PC_XaPrefetchHint(2);
    assert(!PC_XaPrefetchCopy(2, sector));
    SDL_setenv("VH_THREADS", "3", 1);
    PC_XaPrefetchMount(argv[1]);
    PC_XaPrefetchHint(2);
    CheckSector(2);
    CheckSector(17);
    PC_XaPrefetchHint(17);
    CheckSector(18);
    CheckSector(17); /* ready window can still serve buffered sectors */
    assert(!PC_XaPrefetchCopy(62, sector));
    PC_XaPrefetchHint(40);
    PC_XaPrefetchHint(91);
    CheckSector(91);
    CheckSector(95);
    assert(!PC_XaPrefetchCopy(96, sector)); /* partial end window */
    PC_XaPrefetchHint(8);
    PC_XaPrefetchMount(NULL); /* shutdown with a pending or in-flight request */
    assert(!PC_XaPrefetchCopy(8, sector));
    PC_XaPrefetchMount(NULL);
    SDL_Quit();
    puts("XA read-ahead sector identity, seek, EOF, mode 1 and shutdown PASS");
    return 0;
}
