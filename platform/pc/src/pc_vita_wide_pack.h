#ifndef VH_PC_VITA_WIDE_PACK_H
#define VH_PC_VITA_WIDE_PACK_H

#include <SDL2/SDL.h>

/* Clip each affine triangle to one wing before removing the gap between the
 * two wings. Tint and encoded atlas tile are constant across a triangle. */
static inline int PC_WideClipEdge(const SDL_Vertex *in, int count, SDL_Vertex *out,
                                  float boundary, int keepRight) {
    if (!count) return 0;
    int written = 0;
    SDL_Vertex prev = in[count - 1];
    int prevInside = keepRight ? prev.position.x >= boundary : prev.position.x <= boundary;
    for (int i = 0; i < count; i++) {
        SDL_Vertex next = in[i];
        int nextInside = keepRight ? next.position.x >= boundary : next.position.x <= boundary;
        if (prevInside != nextInside && prev.position.x != boundary && next.position.x != boundary) {
            float t = (boundary - prev.position.x) / (next.position.x - prev.position.x);
            SDL_Vertex edge = prev;
            edge.position.x = boundary;
            edge.position.y += t * (next.position.y - prev.position.y);
            edge.tex_coord.x += t * (next.tex_coord.x - prev.tex_coord.x);
            edge.tex_coord.y += t * (next.tex_coord.y - prev.tex_coord.y);
            out[written++] = edge;
        }
        if (nextInside) out[written++] = next;
        prev = next;
        prevInside = nextInside;
    }
    return written;
}

static inline int PC_WidePackTriangle(const SDL_Vertex tri[3], SDL_Vertex *out, int capacity,
                                     int scale, int wing, int side) {
    float width = (float)wing / scale;
    float left = side ? 320.0f : -width;
    float right = side ? 320.0f + width : 0.0f;
    float a = tri[0].position.x, b = tri[1].position.x, c = tri[2].position.x;
    if ((a <= left && b <= left && c <= left) || (a >= right && b >= right && c >= right))
        return 0;
    SDL_Vertex lo[4], clipped[5];
    int count = PC_WideClipEdge(tri, 3, lo, left, 1);
    count = PC_WideClipEdge(lo, count, clipped, right, 0);
    if (count < 3) return 0;
    int vertices = 3 * (count - 2);
    if (vertices > capacity) return -1;
    for (int i = 0; i < count; i++)
        clipped[i].position.x = (clipped[i].position.x - left + side * width) * (160.0f / width);
    for (int i = 1; i + 1 < count; i++) {
        *out++ = clipped[0];
        *out++ = clipped[i];
        *out++ = clipped[i + 1];
    }
    return vertices;
}
#endif
