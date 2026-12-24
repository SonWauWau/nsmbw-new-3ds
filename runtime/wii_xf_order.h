/* wii_xf_order.h - the vertices and triangles of a kept run (vertex cache, wii_gx.c) in an order the GPU reads well (CIA 45).
 *
 * The game's lists are thousands of short strips made for the Wii: after wii_gx.c has found the equal vertices (unify), a run uses about a
 * quarter of its vertices, scattered over all of them, and most of those the GPU computes twice. On the 2DS a vertex read next to the last
 * one costs 57 ns, one from elsewhere 145 (gx_bench.h, CIA 44). So:
 *   wii_xf_solid     leaves out triangles that name a vertex twice (they join strips and have no area)
 *   wii_xf_fans      goes from vertex to vertex and draws all triangles round it, always one the GPU has just computed ("tipsify", Sander,
 *                    Nehab, Barczak 2007). Only for runs whose order nobody sees: the depth test decides, nothing is blended
 *   wii_xf_renumber  numbers the vertices in the order of their first use
 * The corners of a triangle keep their order (it says which side it shows). Header only: wii_gx.c, test_xf_order.c. */
#ifndef WII_XF_ORDER_H
#define WII_XF_ORDER_H
#include <stdint.h>
#include <string.h>

#define WII_XF_ORDER_MOST 24576u         /* longer runs stay in their order (indices, vertices) */
#define WII_XF_ORDER_VERTS 8192u
#define WII_XF_FIFO 14u                  /* so many computed vertices are taken to be kept. The real number is not published */
typedef struct WiiXfOrder {              /* for one run at a time */
    uint16_t at[WII_XF_ORDER_VERTS + 1]; /* vertex v's triangles: of[at[v] .. at[v + 1]) */
    uint16_t of[WII_XF_ORDER_MOST];
    uint16_t live[WII_XF_ORDER_VERTS];   /* triangles of v still to be drawn */
    uint16_t when[WII_XF_ORDER_VERTS];   /* v was computed as the when[v]th */
    uint16_t past[WII_XF_ORDER_MOST];    /* corners drawn, the last one on top */
    uint16_t out[WII_XF_ORDER_MOST];
    uint8_t done[WII_XF_ORDER_MOST / 3 + 1];
} WiiXfOrder;

static inline unsigned wii_xf_solid(uint16_t* idx, unsigned ni)
{
    unsigned n = 0;
    for (unsigned i = 0; i + 3 <= ni; i += 3) {
        const uint16_t a = idx[i], b = idx[i + 1], c = idx[i + 2];
        if (a == b || a == c || b == c) continue;
        idx[n] = a; idx[n + 1] = b; idx[n + 2] = c; n += 3;
    }
    return n;
}
/* perm[new] = old, at most ni of them; map: nv entries of scratch. Returns how many vertices are used */
static inline unsigned wii_xf_renumber(uint16_t* idx, unsigned ni, unsigned nv, uint16_t* perm, uint16_t* map)
{
    unsigned n = 0;
    memset(map, 0xFF, nv * sizeof *map);
    for (unsigned i = 0; i < ni; i++) {
        const unsigned v = idx[i];
        if (map[v] == 0xFFFFu) { map[v] = (uint16_t)n; perm[n++] = (uint16_t)v; }
        idx[i] = map[v];
    }
    return n;
}
/* ni: a multiple of 3; vertices 0 .. nv-1 */
static inline void wii_xf_fans(uint16_t* idx, unsigned ni, unsigned nv, WiiXfOrder* o)
{
    if (ni < 6 || ni > WII_XF_ORDER_MOST || nv > WII_XF_ORDER_VERTS) return;
    memset(o->live, 0, nv * sizeof o->live[0]);
    for (unsigned i = 0; i < ni; i++) o->live[idx[i]]++;
    unsigned sum = 0;
    for (unsigned v = 0; v < nv; v++) { o->at[v] = (uint16_t)sum; sum += o->live[v]; }
    o->at[nv] = (uint16_t)sum;
    memcpy(o->when, o->at, nv * sizeof o->when[0]);
    for (unsigned i = 0; i < ni; i++) o->of[o->when[idx[i]]++] = (uint16_t)(i / 3);
    memset(o->when, 0, nv * sizeof o->when[0]);
    memset(o->done, 0, ni / 3);
    unsigned n = 0, top = 0, next = 0, clock = WII_XF_FIFO + 1;
    int f = 0;                                   /* the vertex whose triangles are drawn now */
    while (f >= 0) {
        const unsigned from = top;
        for (unsigned k = o->at[f]; k < o->at[f + 1]; k++) {
            const unsigned t = o->of[k];
            if (o->done[t]) continue;
            o->done[t] = 1;
            for (unsigned c = 0; c < 3; c++) {
                const unsigned v = idx[t * 3 + c];
                o->out[n++] = (uint16_t)v; o->past[top++] = (uint16_t)v; o->live[v]--;
                if (clock - o->when[v] > WII_XF_FIFO) o->when[v] = (uint16_t)clock++;
            }
        }
        /* the next one: of those just drawn the one computed longest ago that is still there when all its triangles are drawn */
        int best = -1, bp = -1;
        for (unsigned k = from; k < top; k++) {
            const unsigned v = o->past[k];
            if (!o->live[v]) continue;
            const unsigned age = clock - o->when[v];
            const int p = age + 2u * o->live[v] <= WII_XF_FIFO ? (int)age : 0;
            if (p > bp) { bp = p; best = (int)v; }
        }
        while (best < 0 && top) { const unsigned v = o->past[--top]; if (o->live[v]) best = (int)v; }      /* a dead end: back */
        while (best < 0 && next < nv) { if (o->live[next]) best = (int)next; next++; }
        f = best;
    }
    memcpy(idx, o->out, ni * sizeof *idx);
}
#endif
