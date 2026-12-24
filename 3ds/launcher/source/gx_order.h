/* gx_order.h - looks through finished GPU command lists for mistakes in the ORDER of the writes. Azahar draws the right picture
 * whatever the order is, the hardware does not (hardware run 7: a white screen on the 2DS only), so nothing else finds them:
 *  1. target: what was drawn stays in the GPU's frame buffer cache until FRAMEBUFFER_FLUSH. It must be written back before the
 *     cache is emptied or another render target is set, or those pixels are lost or old for whoever reads the target;
 *  2. end: the same at the end of a list (what comes next in the queue may read or clear the target);
 *  3. cache: a texture that was drawn into is read before the texture cache was emptied (old texels);
 *  4. self: a draw reads the target it draws into;
 *  5. form: the list cannot be read.
 * It proves nothing else about the hardware. gx_citro.c --gx-order-check runs it over every frame sent in parts; test_gx_order.c. */
#ifndef GX_ORDER_H
#define GX_ORDER_H
#include <stdint.h>

enum { GX_ORDER_TARGET, GX_ORDER_END, GX_ORDER_CACHE, GX_ORDER_SELF, GX_ORDER_FORM, GX_ORDER_KINDS };
typedef struct GxOrder {
    uint32_t reg[0x400];
    int dirty;                          /* something was drawn and not written back */
    uint32_t drawn[32]; unsigned ndrawn;/* colour targets drawn into since the texture cache was last emptied (address / 8) */
    uint64_t lists, draws, bad[GX_ORDER_KINDS];
    uint64_t first[GX_ORDER_KINDS];     /* draw number of the first one of each kind */
} GxOrder;

static inline void gx_order_bad(GxOrder* g, int k) { if (!g->bad[k]++) g->first[k] = g->draws; }
/* which texture units (bits) the combiner reads: sources 3, 4, 5 in its six stages */
static inline unsigned gx_order_units(const GxOrder* g)
{
    static const uint16_t stage[6] = {0xC0, 0xC8, 0xD0, 0xD8, 0xF0, 0xF8};
    unsigned u = 0;
    for (int i = 0; i < 6; i++) for (int s = 0; s < 32; s += s == 8 ? 8 : 4) {
        const unsigned v = g->reg[stage[i]] >> s & 15;
        if (v >= 3 && v <= 5) u |= 1u << (v - 3);
    }
    return u & g->reg[0x80] & 7u;
}
static inline void gx_order_draw(GxOrder* g)
{
    static const uint16_t addr[3] = {0x85, 0x95, 0x9D};
    const uint32_t col = g->reg[0x11D];
    const unsigned units = gx_order_units(g);
    g->draws++;
    for (int u = 0; u < 3; u++) if (units >> u & 1) {
        const uint32_t a = g->reg[addr[u]];
        if (a == col) { gx_order_bad(g, GX_ORDER_SELF); continue; }
        for (unsigned i = 0; i < g->ndrawn; i++) if (g->drawn[i] == a) { gx_order_bad(g, GX_ORDER_CACHE); break; }
    }
    g->dirty = 1;
    for (unsigned i = 0; i < g->ndrawn; i++) if (g->drawn[i] == col) return;
    if (g->ndrawn < 32) g->drawn[g->ndrawn++] = col;
}
static inline void gx_order_run(GxOrder* g, const uint32_t* c, const uint32_t* end)
{
    while (c < end) {
        if (end - c < 2) { gx_order_bad(g, GX_ORDER_FORM); return; }
        const uint32_t h = c[1];
        const unsigned mask = h >> 16 & 15, n = (h >> 20 & 0xFF) + 1, inc = h >> 31, words = (n + 2u) & ~1u;
        if ((unsigned)(end - c) < words) { gx_order_bad(g, GX_ORDER_FORM); return; }
        for (unsigned i = 0; i < n; i++) {
            const uint32_t v = i ? c[1 + i] : c[0];
            const unsigned r = (h & 0x3FF) + (inc ? i : 0);
            uint32_t m = 0;
            for (int b = 0; b < 4; b++) if (mask >> b & 1) m |= 0xFFu << 8 * b;
            if (r >= 0x400) { gx_order_bad(g, GX_ORDER_FORM); return; }
            const uint32_t old = g->reg[r];
            g->reg[r] = (old & ~m) | (v & m);
            switch (r) {
            case 0x111: g->dirty = 0; break;
            case 0x110: if (g->dirty) gx_order_bad(g, GX_ORDER_TARGET); g->dirty = 0; break;
            case 0x11C: case 0x11D: if (g->reg[r] != old && g->dirty) { gx_order_bad(g, GX_ORDER_TARGET); g->dirty = 0; } break;
            case 0x080: if (m & v & 0x10000u) g->ndrawn = 0; break;
            case 0x22E: case 0x22F: gx_order_draw(g); break;
            case 0x010: g->lists += i == 0; if (g->dirty) { gx_order_bad(g, GX_ORDER_END); g->dirty = 0; } break;
            default: break;
            }
        }
        c += words;
    }
}
#endif
