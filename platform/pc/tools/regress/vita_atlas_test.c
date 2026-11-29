#include "pc_atlas_index.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

typedef struct {
    unsigned page, clut, rgb, window, blend;
    int x, y, w, h;
} Request;

typedef struct {
    PcAtlasIndex index;
    Request key[PC_ATLAS_ENTRIES + 1];
    unsigned edge, x, y, row, peak, legacy;
    unsigned long long lookups, probes, hits, superset, uploads, evictions, resets, retries;
    unsigned long long entryFailures, shelfFailures, rejects, shown, budget;
} Model;

enum Result { OK, ENTRY, SHELF, BUDGET };

static void Reset(Model *m) {
    PC_AtlasClearIndex(&m->index);
    m->x = m->y = 4;
    m->row = 0;
    m->resets++;
}

static enum Result RequestTexture(Model *m, const Request *q, unsigned *remaining) {
    unsigned bucket = PC_AtlasBucket(q->page, q->clut, q->rgb, q->window, q->blend);
    unsigned exact = 0, contained = 0;
    unsigned slot = m->legacy ? 1 : m->index.head[bucket];
    m->lookups++;
    for (; slot && slot <= m->index.used; slot = m->legacy ? slot + 1 : m->index.link[slot].next) {
        const Request *e = &m->key[slot];
        m->probes++;
        if (e->page != q->page || e->clut != q->clut || e->rgb != q->rgb ||
            e->window != q->window || e->blend != q->blend) continue;
        if (e->x == q->x && e->y == q->y && e->w == q->w && e->h == q->h) {
            exact = slot;
            break;
        }
        if (!m->legacy && !q->blend && !contained &&
            PC_AtlasContains(e->x, e->y, e->w, e->h, q->x, q->y, q->w, q->h)) contained = slot;
    }
    slot = exact ? exact : contained;
    if (slot) {
        m->index.link[slot].recent = 1;
        m->hits += 1;
        m->superset += exact == 0;
        return OK;
    }
    unsigned bytes = 4 * q->w * q->h;
    if (remaining && bytes > *remaining) { m->budget++; return BUDGET; }
    if (m->legacy && m->index.used == m->index.limit) { m->entryFailures++; return ENTRY; }
    unsigned x = m->x, y = m->y, row = m->row;
    if (!PC_AtlasPlace(m->edge, q->w, q->h, &x, &y, &row)) { m->shelfFailures++; return SHELF; }
    int evicted;
    slot = PC_AtlasInsert(&m->index, bucket, &evicted);
    m->evictions += evicted;
    m->key[slot] = *q;
    m->x = x + q->w;
    m->y = y;
    m->row = row > (unsigned)q->h ? row : (unsigned)q->h;
    m->uploads += bytes;
    if (remaining) *remaining -= bytes;
    if (m->index.live > m->peak) m->peak = m->index.live;
    return OK;
}

static enum Result WingPass(Model *model, size_t count, const Request *requests, unsigned *remaining) {
    for (size_t i = 0; i < count; i++) {
        enum Result r = RequestTexture(model, &requests[i], remaining);
        if (r != OK) return r;
    }
    return OK;
}

static void Frame(Model *m, size_t nativeCount, size_t wingCount, const Request *native, const Request *wing) {
    for (size_t i = 0; i < nativeCount; i++) {
        enum Result r = RequestTexture(m, &native[i], NULL);
        if (r == ENTRY || r == SHELF) {
            Reset(m);
            assert(RequestTexture(m, &native[i], NULL) == OK);
        }
    }
    unsigned remaining = 256 * 1024;
    enum Result result = WingPass(m, wingCount, wing, &remaining);
    if (result == SHELF && !m->legacy) {
        Reset(m);
        m->retries++;
        result = WingPass(m, wingCount, wing, &remaining);
    }
    if (result == OK) m->shown++;
    else m->rejects++;
    if (result == ENTRY || result == SHELF) Reset(m);
}

static void UnitChecks(void) {
    Model m = {.index.limit = 2, .edge = 1020, .x = 4, .y = 4};
    Request tile = {0,0,0,0,0,32,40,8,8};
    assert(RequestTexture(&m, &tile, NULL) == OK);
    Request sub = tile;
    sub.x += 2; sub.y += 3; sub.w -= 2; sub.h -= 3;
    assert(RequestTexture(&m, &sub, NULL) == OK && m.hits == 1);
    tile.rgb = 1;
    assert(RequestTexture(&m, &tile, NULL) == OK);
    unsigned before = m.x;
    tile.rgb = 2;
    assert(RequestTexture(&m, &tile, NULL) == OK && m.evictions == 1);
    assert(m.x == before + tile.w && m.resets == 0 && m.index.live == 2);
    unsigned bucket = PC_AtlasBucket(tile.page, tile.clut, tile.rgb, tile.window, tile.blend);
    PC_AtlasRemove(&m.index, m.index.head[bucket]);
    tile.rgb = 3;
    assert(RequestTexture(&m, &tile, NULL) == OK && m.evictions == 1);

    /* A deliberately exhausted shelf requires one bounded restage. */
    Reset(&m);
    m.y = m.edge - 6;
    Frame(&m, 0, 1, NULL, &tile);
    assert(m.shelfFailures == 1 && m.retries == 1 && m.shown == 1 && m.rejects == 0);
    m.edge = 5;
    tile.rgb = 4;
    Frame(&m, 0, 1, NULL, &tile);
    assert(m.retries == 2 && m.rejects == 1);
    puts("Atlas metadata eviction, contained keys, immutable shelf allocations, invalidation and bounded retry PASS");
}

static void Replay(const char *path, unsigned limit, unsigned legacy) {
    FILE *file = fopen(path, "r");
    assert(file);
    static Request native[4096], wing[4096];
    size_t n = 0, w = 0, frames = 0;
    Model model = {.index.limit = limit, .edge = 1020, .legacy = legacy, .x = 4, .y = 4};
    int started = 0;
    char kind;
    clock_t work = 0;
    while (fscanf(file, " %c", &kind) == 1) {
        if (kind == 'F') {
            if (started) {
                clock_t start = clock();
                Frame(&model, n, w, native, wing);
                work += clock() - start;
                frames++;
            }
            started = 1;
            n = w = 0;
            continue;
        }
        assert(kind == 'N' || kind == 'W');
        assert(n < 4096 && w < 4096);
        Request *r = kind == 'N' ? &native[n++] : &wing[w++];
        int fields = fscanf(file, "%u%u%u%u%u%d%d%d%d",
                            &r->page, &r->clut, &r->rgb, &r->window, &r->blend, &r->x, &r->y, &r->w, &r->h);
        assert(fields == 9 && r->w > 0 && r->h > 0 && r->w <= 256 && r->h <= 256);
    }
    assert(started && frames);
    clock_t start = clock();
    Frame(&model, n, w, native, wing);
    work += clock() - start;
    frames++;
    printf("model=%s limit=%u frames=%zu live=%u peak=%u lookups=%llu probes=%llu hits=%llu superset=%llu "
           "uploadBytes=%llu evictions=%llu resets=%llu retries=%llu entryFailures=%llu "
           "shelfFailures=%llu budget=%llu rejected=%llu shown=%llu cpuMs=%.2f\n",
           legacy ? "legacy" : "stable", limit, frames, model.index.live, model.peak,
           model.lookups, model.probes, model.hits, model.superset, model.uploads, model.evictions,
           model.resets, model.retries, model.entryFailures, model.shelfFailures,
           model.budget, model.rejects, model.shown, 1000.0 * work / CLOCKS_PER_SEC);
    if (!legacy) assert(model.entryFailures == 0 && model.peak <= limit);
    fclose(file);
}

int main(int argc, char **argv) {
    UnitChecks();
    if (argc == 2) {
        Replay(argv[1], 512, 1);
        Replay(argv[1], PC_ATLAS_ENTRIES, 0);
        Replay(argv[1], 256, 0);
        Replay(argv[1], 96, 0);
    }
    return 0;
}
