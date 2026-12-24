/* wii_efb_map.h - where the EFB is known to hold one colour, one alpha, one depth (since its last clear), in cells of 32 x 8 pixels.
 *
 * Why (hardware run 9, 2026-12-22): of the world map's 889,000 pixels a frame 42 % changed nothing, in level 1-1 45 %. The game
 * copies the whole EFB twice for an effect that is not there (nothing was drawn since the last clear), clears what is clear, and
 * draws the empty copies over the screen. With this map wii_gx.c knows a copy's content without the GPU (one colour) and that a
 * clear changes nothing. Pure: test_wii_efb_map.c compares it with an EFB of single pixels. */
#ifndef WII_EFB_MAP_H
#define WII_EFB_MAP_H
#include <stdint.h>
#include <string.h>
#define EFB_MAP_W 640
#define EFB_MAP_H 528
#define EFB_MAP_ROWS (EFB_MAP_H / 8)
enum { EFB_RGB, EFB_A, EFB_Z, EFB_KINDS };
typedef struct EfbMap {
    uint32_t is[EFB_KINDS][2][EFB_MAP_ROWS];     /* bit x of line y: every pixel of the cell holds val[kind][0 or 1] */
    uint32_t val[EFB_KINDS][2];                  /* 0xRRGGBB, alpha, 24-bit depth: two of each (the picture's and that of the light maps beside it) */
} EfbMap;

static inline void efb_map_none(EfbMap* m) { memset(m, 0, sizeof *m); }
/* cells x0..x1, y0..y1 (inclusive) that the rectangle touches (whole = 0) or covers wholly (1); 0: none. Beyond the EFB is nothing. */
static inline int efb_map_cells(int x, int y, int w, int h, int whole, int c[4])
{
    int x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > EFB_MAP_W) x1 = EFB_MAP_W;
    if (y1 > EFB_MAP_H) y1 = EFB_MAP_H;
    if (x >= x1 || y >= y1) return 0;
    if (whole) { c[0] = (x + 31) >> 5; c[1] = (x1 >> 5) - 1; c[2] = (y + 7) >> 3; c[3] = (y1 >> 3) - 1; }
    else { c[0] = x >> 5; c[1] = (x1 - 1) >> 5; c[2] = y >> 3; c[3] = (y1 - 1) >> 3; }
    return c[0] <= c[1] && c[2] <= c[3];
}
static inline uint32_t efb_map_bits(int a, int b) { return (b >= 31 ? ~0u : (1u << (b + 1)) - 1) & ~((1u << a) - 1); }
/* something may have been drawn in the rectangle */
static inline void efb_map_drawn(EfbMap* m, int kind, int x, int y, int w, int h)
{
    int c[4];
    if (!efb_map_cells(x, y, w, h, 0, c)) return;
    const uint32_t b = efb_map_bits(c[0], c[1]);
    for (int r = c[2]; r <= c[3]; r++) { m->is[kind][0][r] &= ~b; m->is[kind][1][r] &= ~b; }
}
/* the rectangle holds v and nothing else; 0: not known */
static inline int efb_map_holds(const EfbMap* m, int kind, int x, int y, int w, int h, uint32_t* v)
{
    int c[4];
    if (x < 0 || y < 0 || x + w > EFB_MAP_W || y + h > EFB_MAP_H || !efb_map_cells(x, y, w, h, 0, c)) return 0;
    const uint32_t b = efb_map_bits(c[0], c[1]);
    for (int s = 0; s < 2; s++) {
        int r = c[2];
        while (r <= c[3] && (m->is[kind][s][r] & b) == b) r++;
        if (r > c[3]) { *v = m->val[kind][s]; return 1; }
    }
    return 0;
}
/* the smallest rectangle (of whole cells, cut to this one) that has everything not known to hold v; 0: there is nothing such */
static inline int efb_map_rest(const EfbMap* m, int kind, int x, int y, int w, int h, uint32_t v, int r[4])
{
    int c[4], x0 = 99, x1 = -1, y0 = 0, y1 = -1;
    if (!efb_map_cells(x, y, w, h, 0, c)) return 0;
    const uint32_t b = efb_map_bits(c[0], c[1]);
    for (int l = c[2]; l <= c[3]; l++) {
        const uint32_t n = ~((m->val[kind][0] == v ? m->is[kind][0][l] : 0) | (m->val[kind][1] == v ? m->is[kind][1][l] : 0)) & b;
        if (!n) continue;
        const int lo = __builtin_ctz(n), hi = 31 - __builtin_clz(n);
        if (y1 < 0) y0 = l;
        y1 = l;
        if (lo < x0) x0 = lo;
        if (hi > x1) x1 = hi;
    }
    if (y1 < 0) return 0;
    r[0] = x0 * 32 > x ? x0 * 32 : x; r[1] = y0 * 8 > y ? y0 * 8 : y;
    r[2] = (x1 + 1) * 32 < x + w ? (x1 + 1) * 32 : x + w; r[3] = (y1 + 1) * 8 < y + h ? (y1 + 1) * 8 : y + h;
    return 1;
}
/* forget one value: its cells are not known any more */
static inline void efb_map_forget(EfbMap* m, int kind, int s) { memset(m->is[kind][s], 0, sizeof m->is[kind][s]); }
/* the rectangle has been cleared to v. Two values a kind are kept: a third one takes the place of the one fewer cells have */
static inline void efb_map_cleared(EfbMap* m, int kind, int x, int y, int w, int h, uint32_t v)
{
    int c[4], s = m->val[kind][0] == v ? 0 : 1;
    uint32_t keep[EFB_MAP_ROWS] = {0};
    if (m->val[kind][s] != v) {
        unsigned n[2] = {0, 0};
        efb_map_drawn(m, kind, x, y, w, h);
        for (int i = 0; i < 2; i++) for (int r = 0; r < EFB_MAP_ROWS; r++) n[i] += (unsigned)__builtin_popcount(m->is[kind][i][r]);
        s = n[1] <= n[0];
        efb_map_forget(m, kind, s);
        m->val[kind][s] = v;
    } else if (efb_map_cells(x, y, w, h, 0, c)) {      /* cells at its edge that held v already still do */
        const uint32_t b = efb_map_bits(c[0], c[1]);
        for (int r = c[2]; r <= c[3]; r++) keep[r] = m->is[kind][s][r] & b;
        efb_map_drawn(m, kind, x, y, w, h);
        for (int r = c[2]; r <= c[3]; r++) m->is[kind][s][r] |= keep[r];
    }
    if (!efb_map_cells(x, y, w, h, 1, c)) return;
    const uint32_t b = efb_map_bits(c[0], c[1]);
    for (int r = c[2]; r <= c[3]; r++) m->is[kind][s][r] |= b;
}
#endif
