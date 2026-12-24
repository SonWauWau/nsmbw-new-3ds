/* gx_direct.c - see gx_direct.h */
#include "gx_direct.h"
#include "gx_scissor.h"
#include "gx_zrange.h"
#include "wii_words.h"
#include <stddef.h>
#include <string.h>

/* a command: first value, header (register | byte mask << 16 | (values - 1) << 20 | incremental << 31), the other values, padded
 * to an even number of words */
#define HDR(reg, mask, n, inc) ((uint32_t)(reg) | (uint32_t)(mask) << 16 | (uint32_t)((n) - 1) << 20 | (uint32_t)(inc) << 31)
static inline uint32_t* w1(uint32_t* c, unsigned reg, unsigned mask, uint32_t v) { c[0] = v; c[1] = HDR(reg, mask, 1, 0); return c + 2; }
static inline uint32_t* wn(uint32_t* c, unsigned reg, const uint32_t* v, unsigned n)   /* registers reg .. reg + n - 1 */
{
    c[0] = v[0]; c[1] = HDR(reg, 15, n, 1);
    for (unsigned i = 1; i < n; i++) c[1 + i] = v[i];
    if (!(n & 1)) c[1 + n] = 0;
    return c + ((n + 2u) & ~1u);
}

uint32_t gxd_f24(float f)
{
    uint32_t u; memcpy(&u, &f, 4);
    if (!(u << 1)) return 0;
    const uint32_t s = u >> 31;
    const int e = (int)(u >> 23 & 0xFF) - 0x40;
    return e >= 0 ? (u >> 7 & 0xFFFF) | (uint32_t)e << 16 | s << 23 : s << 23;
}

void gxd_reset(GxDirect* d) { d->known = 0; }

static inline int same(const void* a, const void* b, unsigned words)   /* both 4-aligned */
{
    const uint32_t *p = a, *q = b;
    for (unsigned i = 0; i < words; i++) if (p[i] != q[i]) return 0;
    return 1;
}
static inline void copy(void* a, const void* b, unsigned words)
{
    uint32_t* p = a; const uint32_t* q = b;
    for (unsigned i = 0; i < words; i++) p[i] = q[i];
}

int gxd_same_state(const GxDirect* d, const WiiPicaState* st) { return d->known && wii_words_same(&d->st, st, sizeof *st / 4); }

/* n float uniforms from register r on; the GPU takes them w, z, y, x (float32 mode) */
static uint32_t* put_uniforms(GxDirect* d, uint32_t* c, unsigned r, const float* v, unsigned n)
{
    copy(d->u[r], v, 4 * n);
    const uint32_t* s = (const uint32_t*)(const void*)d->u[r];
    c = w1(c, 0x2C0, 15, 0x80000000u | r);
    c[0] = s[3]; c[1] = HDR(0x2C1, 15, 4 * n, 0); c[2] = s[2]; c[3] = s[1]; c[4] = s[0];
    uint32_t* o = c + 5;
    for (unsigned i = 1; i < n; i++, o += 4) { s += 4; o[0] = s[3]; o[1] = s[2]; o[2] = s[1]; o[3] = s[0]; }
    *o++ = 0;                                    /* 1 + 4n words: one of padding */
    return o;
}
static inline uint32_t* uniform(GxDirect* d, uint32_t* c, int r, const float* v, unsigned n)
{
    return same(d->u[r], v, 4 * n) ? c : put_uniforms(d, c, (unsigned)r, v, n);
}

static uint32_t* put_state(GxDirect* d, uint32_t* c, const WiiPicaState* s, int all)
{
    static const uint16_t tev_reg[WII_PICA_STAGES] = {0xC0, 0xC8, 0xD0, 0xD8, 0xF0, 0xF8};
    for (int i = 0; i < WII_PICA_STAGES; i++) {
        uint32_t v[5] = {0x000F000Fu, 0, 0, 0xFFFFFFFFu, 0};             /* past the last stage: REPLACE PREVIOUS */
        if (i < s->nstages) {
            const WiiPicaStage* p = &s->st[i];
            v[0] = (uint32_t)(p->src_rgb[0] | p->src_rgb[1] << 4 | p->src_rgb[2] << 8) | (uint32_t)(p->src_a[0] | p->src_a[1] << 4 | p->src_a[2] << 8) << 16;
            v[1] = (uint32_t)(p->op_rgb[0] | p->op_rgb[1] << 4 | p->op_rgb[2] << 8) | (uint32_t)(p->op_a[0] | p->op_a[1] << 4 | p->op_a[2] << 8) << 12;
            v[2] = (uint32_t)p->func_rgb | (uint32_t)p->func_a << 16;
            v[3] = (uint32_t)p->konst[0] | (uint32_t)p->konst[1] << 8 | (uint32_t)p->konst[2] << 16 | (uint32_t)p->konst[3] << 24;
            v[4] = (uint32_t)p->scale_rgb | (uint32_t)p->scale_a << 16;
        }
        if (all || !same(d->tev[i], v, 5)) { copy(d->tev[i], v, 5); c = wn(c, tev_reg[i], v, 5); }
    }
    const uint32_t tb = (uint32_t)(s->buf_upd_rgb & 15) << 8 | (uint32_t)(s->buf_upd_a & 15) << 12;
    if (all || tb != d->tevbuf) c = w1(c, 0xE0, 2, d->tevbuf = tb);      /* byte 1 only: byte 0 is the fog mode */
    const uint32_t bc = (uint32_t)s->buf_color[0] | (uint32_t)s->buf_color[1] << 8 | (uint32_t)s->buf_color[2] << 16 | (uint32_t)s->buf_color[3] << 24;
    if (all || bc != d->bufcolor) c = w1(c, 0xFD, 15, d->bufcolor = bc);
    const uint32_t eq = s->blend_on ? s->blend_eq : PICA_BLEND_ADD, sf = s->blend_on ? s->blend_src : PICA_BF_ONE, df = s->blend_on ? s->blend_dst : PICA_BF_ZERO;
    const uint32_t bl = eq | eq << 8 | sf << 16 | df << 20 | sf << 24 | df << 28;
    if (all || bl != d->blend) c = w1(c, 0x101, 15, d->blend = bl);
    const uint32_t at = (uint32_t)(s->atest_on != 0) | (uint32_t)(s->atest_func & 7) << 4 | (uint32_t)s->atest_ref << 8;
    if (all || at != d->alpha) c = w1(c, 0x104, 15, d->alpha = at);
    /* the PICA writes depth only with the test on: GX z-update without z-compare = test ALWAYS (as apply_state) */
    const uint32_t mask = (s->write_rgb ? 7u : 0u) | (s->write_a ? 8u : 0u) | (s->zwrite ? 16u : 0u);
    const uint32_t dt = (uint32_t)(s->ztest_on || s->zwrite) | (uint32_t)((s->ztest_on ? gx_zfunc(s->zfunc, d->zmode) : PICA_ALWAYS) & 7) << 4 | mask << 8;
    if (all || dt != d->depth) c = w1(c, 0x107, 15, d->depth = dt);
    uint32_t box[4], sv[3];
    gx_scissor_box(s->sc_x0, s->sc_y0, s->sc_x1, s->sc_y1, d->pix_w, d->pix_h, d->flip, box);
    gx_scissor_regs(box, sv);
    if (all || !same(sv, d->sci, 3)) { copy(d->sci, sv, 3); c = wn(c, 0x65, sv, 3); }
    const uint32_t cull = gx_cull_reg(s->cull, d->flip);
    if (all || cull != d->cull) c = w1(c, 0x40, 15, d->cull = cull);
    const uint32_t gas = (0xAF02u >> 2 * (dt >> 4 & 7) & 3) << 24;       /* the gas depth function (nothing here draws gas): as citro3d */
    if (all || gas != d->gas) c = w1(c, 0x126, 8, d->gas = gas);
    return c;
}

/* the draw, as C3D_DrawElements(GPU_TRIANGLES, nidx, C3D_UNSIGNED_SHORT, ...) */
static uint32_t* put_draw(uint32_t* c, uint32_t idx_off, unsigned nidx)
{
    c = w1(c, 0x25E, 2, 0x300u);
    c = w1(c, 0x25F, 15, 1);
    c = w1(c, 0x227, 15, idx_off | 0x80000000u);
    c = w1(c, 0x228, 15, nidx);
    c = w1(c, 0x22A, 15, 0);
    c = w1(c, 0x229, 2, 0x100u);
    c = w1(c, 0x253, 2, 0x100u);
    c = w1(c, 0x245, 1, 0);
    c = w1(c, 0x22F, 15, 1);
    c = w1(c, 0x245, 1, 1);
    c = w1(c, 0x229, 2, 0);
    c = w1(c, 0x253, 2, 0);
    c = w1(c, 0x231, 15, 1);
    c = w1(c, 0x25E, 8, 0);
    c = w1(c, 0x25E, 8, 0);
    return c;
}
uint32_t* gxd_again(GxDirect* d, uint32_t* cmd, uint32_t idx_off, unsigned nidx)
{
    uint32_t* const c = put_draw(cmd, idx_off, nidx);
    d->words += (uint64_t)(c - cmd);
    return c;
}

uint32_t* gxd_draw(GxDirect* d, uint32_t* c, const WiiPicaState* st, const GxdTex tex[WII_PICA_TEXUNITS], const WiiGxXf* x,
                   const WiiGxXfLoc* loc, const float clip[4][4], const WiiXfFold* fold, const WiiXfLayout* lay,
                   const uint32_t off[WII_GX_XF_INPUTS], uint32_t idx_off, unsigned nidx)
{
    uint32_t* const c0 = c;
    const int all = !d->known;
    if (st) { copy(&d->st, st, sizeof *st / 4); c = put_state(d, c, st, all); }
    /* textures; a new one: the GPU's texture cache is emptied (as citro3d does at every bind) */
    int bound = 0;
    static const uint16_t tex_reg[3][2] = {{0x81, 0x8E}, {0x91, 0x96}, {0x99, 0x9E}};
    if (tex) for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
        if (!all && same(&d->tex[u], &tex[u], 6)) continue;
        d->tex[u] = tex[u];
        c = wn(c, tex_reg[u][0], tex[u].r, 5);
        c = w1(c, tex_reg[u][1], 15, tex[u].type);
        bound = 1;
    }
    if (bound) c = w1(c, 0x80, 4, 0x10000u);
    /* vertex arrays: attribute k = input lay->reg[k] */
    _Static_assert(sizeof lay->reg == WII_GX_XF_INPUTS && offsetof(WiiXfLayout, cnt) == offsetof(WiiXfLayout, reg) + 2 * WII_GX_XF_INPUTS, "one block of bytes");
    uint32_t key[GXD_LAY_KEY]; key[GXD_LAY_KEY - 2] = 0; key[GXD_LAY_KEY - 1] = (uint32_t)lay->nattr;
    memcpy(key, lay->reg, 3 * WII_GX_XF_INPUTS);
    if (all || !same(key, d->lay_key, GXD_LAY_KEY)) {
    copy(d->lay_key, key, GXD_LAY_KEY);
    uint32_t a0 = 0, a1 = 0x0FFF0000u, perm = 0;
    for (int k = 0; k < lay->nattr; k++) {
        perm |= (uint32_t)lay->reg[k] << 4 * k;
        if (lay->cnt[k]) { a0 |= (uint32_t)(lay->fmt[k] | (lay->cnt[k] - 1) << 2) << 4 * k; a1 &= ~(0x10000u << k); }
    }
    a1 |= (uint32_t)(lay->nattr - 1) << 28;
    if (all || a0 != d->attr[0] || a1 != d->attr[1]) { d->attr[0] = a0; d->attr[1] = a1; c = wn(c, 0x201, d->attr, 2); }
    if (all || lay->nattr != d->nattr) { d->nattr = lay->nattr; c = w1(c, 0x2B9, 11, 0xA0000000u | (uint32_t)(lay->nattr - 1)); c = w1(c, 0x242, 15, (uint32_t)(lay->nattr - 1)); }
    if (all || perm != d->perm) { const uint32_t v[2] = {perm, 0}; d->perm = perm; c = wn(c, 0x2BB, v, 2); }
    }
    if (all) {                                   /* every buffer: the unused ones have no attributes */
        uint32_t v[36]; memset(v, 0, sizeof v);
        c = wn(c, 0x203, v, 36);
        memset(d->buf, 0, sizeof d->buf); d->nbuf = 0;
    }
    for (int b = 0; b < lay->nbuf || b < d->nbuf; b++) {
        uint32_t v[3] = {0, 0, 0};
        if (b < lay->nbuf) {
            v[0] = off[b];
            for (unsigned j = 0; j < lay->buf[b].n; j++) v[1] |= (uint32_t)lay->buf[b].attr[j] << 4 * j;
            v[2] = (uint32_t)lay->buf[b].stride << 16 | (uint32_t)lay->buf[b].n << 28;
        }
        if (!same(d->buf[b], v, 3)) { copy(d->buf[b], v, 3); c = wn(c, 0x203u + 3u * (unsigned)b, v, 3); }
    }
    d->nbuf = lay->nbuf;
    for (int k = 0; k < lay->nattr; k++) {       /* fixed attributes: at every draw (hardware run 6, gx_citro.c) */
        if (lay->cnt[k]) continue;
        uint32_t* e = d->fix_enc[k];
        if (all || !same(d->fix_val[k], lay->fixed[k], 4)) {
            const float* f = lay->fixed[k];
            const uint32_t X = gxd_f24(f[0]), Y = gxd_f24(f[1]), Z = gxd_f24(f[2]), W = gxd_f24(f[3]);
            copy(d->fix_val[k], f, 4);
            e[0] = Z >> 16 | W << 8; e[1] = Y >> 8 | Z << 16; e[2] = X | Y << 24;
        }
        c = w1(c, 0x232, 15, (uint32_t)k);
        c = wn(c, 0x233, e, 3);
    }
    for (int i = 0; i < 3; i++) d->pend[i] |= x->rows_dirty[i];
    uint32_t bv = 0;
    if (fold) {                                  /* a short path: its vectors, those that differ (runs of them go together) */
        const float (*const g)[4] = (const float (*)[4])&d->u[loc->proj], (*const v)[4] = (const float (*)[4])fold->c;
        for (unsigned i = 0; (i = wii_vec4_diff(g, v, i, fold->n)) < fold->n;) {
            unsigned n = 1;
            while (i + n < fold->n && !same(g[i + n], v[i + n], 4)) n++;
            c = put_uniforms(d, c, (unsigned)loc->proj + i, v[i], n);
            i += n;
        }
        d->over = 1; d->folded++;
        bv = wii_xf_fold_bools(fold, loc, (uint16_t)d->bools);
        if (fold->kind != WII_XF_SKIN) goto draw;     /* the matrix rows are not read */
    }
    /* the matrix rows written since they were sent last (runs of rows go together) */
    for (unsigned r = 0; r < WII_GX_XF_ROWS;) {
        const uint32_t w = d->pend[r >> 5] >> (r & 31);
        if (!w) { r = (r | 31) + 1; continue; }
        r += (unsigned)__builtin_ctz(w);
        unsigned n = 1;
        while (n < 32 && r + n < WII_GX_XF_ROWS && (d->pend[(r + n) >> 5] >> ((r + n) & 31) & 1)) n++;
        if (r >= WII_GX_XF_ROWS) break;
        c = put_uniforms(d, c, (unsigned)loc->xfm + r, x->xfm + 4 * r, n);
        r += n;
    }
    d->pend[0] = d->pend[1] = d->pend[2] = 0;
    if (fold) goto draw;
    c = uniform(d, c, loc->proj, clip[0], 4);
    /* the plan's vectors: WiiGxXf has them in one block (GXD_BLOCK) */
    _Static_assert(offsetof(WiiGxXf, uk) + sizeof x->uk - offsetof(WiiGxXf, pscale) == GXD_BLOCK * 16 && offsetof(WiiGxXf, us) == offsetof(WiiGxXf, pscale) + 80,
                   "pscale csel cmat casel cacst us uo up uk follow each other");
    if (all || d->over) {                        /* from what the GPU has (u[]) */
        d->over = 0;
        uint8_t* r = d->blk_reg;
        *r++ = (uint8_t)loc->pscale; *r++ = (uint8_t)loc->csel; *r++ = (uint8_t)loc->cmat; *r++ = (uint8_t)loc->casel; *r++ = (uint8_t)loc->cacst;
        for (int u = 0; u < WII_PICA_TEXUNITS; u++) *r++ = (uint8_t)loc->us[u];
        for (int u = 0; u < WII_PICA_TEXUNITS; u++) *r++ = (uint8_t)loc->uo[u];
        for (int u = 0; u < WII_PICA_TEXUNITS; u++) for (int k = 0; k < 3; k++) *r++ = (uint8_t)(loc->up[u] + k);
        for (int u = 0; u < WII_PICA_TEXUNITS; u++) *r++ = (uint8_t)loc->uk[u];
        for (unsigned i = 0; i < GXD_BLOCK; i++) copy(d->blk[i], d->u[d->blk_reg[i]], 4);
    }
    const float (*const b)[4] = (const float (*)[4])x->pscale;
    for (unsigned i = 0; (i = wii_vec4_diff(d->blk, b, i, GXD_BLOCK)) < GXD_BLOCK;) {
        unsigned n = 1;                          /* neighbours that differ too go into one command */
        copy(d->blk[i], b[i], 4);
        while (i + n < GXD_BLOCK && d->blk_reg[i + n] == d->blk_reg[i] + n && !same(d->blk[i + n], b[i + n], 4)) { copy(d->blk[i + n], b[i + n], 4); n++; }
        c = put_uniforms(d, c, d->blk_reg[i], b[i], n);
        i += n;
    }
    bv = 1u << loc->b_xf;
    for (int u = 0; u < WII_PICA_TEXUNITS; u++)
        bv |= (uint32_t)(x->u_on[u] != 0) << loc->b_on[u] | (uint32_t)(x->u_stq[u] != 0) << loc->b_stq[u] |
              (uint32_t)(x->u_dual[u] != 0) << loc->b_dual[u] | (uint32_t)(x->u_norm[u] != 0) << loc->b_norm[u];
draw:
    if (bv != d->bools) { d->bools = bv; c = w1(c, 0x2B0, 15, 0x7FFF0000u | bv); }
    c = put_draw(c, idx_off, nidx);
    d->known = 1;
    d->draws++; d->words += (uint64_t)(c - c0);
    return c;
}

int gxd_parse(GxdRegs* g, const uint32_t* c, const uint32_t* end, void (*draw)(void*, const GxdRegs*), void* user)
{
    while (c < end) {
        if (end - c < 2) return -1;
        const uint32_t h = c[1];
        const unsigned reg = h & 0x3FF, mask = h >> 16 & 15, n = (h >> 20 & 0xFF) + 1, inc = h >> 31;
        const unsigned words = (n + 2u) & ~1u;
        if ((unsigned)(end - c) < words) return -2;
        for (unsigned i = 0; i < n; i++) {
            const uint32_t v = i ? c[1 + i] : c[0];
            const unsigned r = reg + (inc ? i : 0);
            uint32_t m = 0;
            for (int b = 0; b < 4; b++) if (mask >> b & 1) m |= 0xFFu << 8 * b;
            if (r >= 0x400) return -3;
            if (r == 0x2C0) { g->uidx = v & 0xFF; g->un = 0; if (!(v >> 31)) return -4; continue; }
            if (r >= 0x2C1 && r <= 0x2C8) {
                if (g->uidx >= 96) return -5;
                g->unif[g->uidx][3 - g->un] = v;     /* w, z, y, x */
                if (++g->un == 4) { g->un = 0; g->uidx++; }
                continue;
            }
            if (r == 0x232) { g->fidx = v & 15; g->fn = 0; continue; }
            if (r >= 0x233 && r <= 0x235) { g->fix[g->fidx][r - 0x233] = v; continue; }
            if (r == 0x80 && (mask & 4) && (v & 0x10000)) { g->cache_clears++; m &= ~0xFF0000u; }
            g->reg[r] = (g->reg[r] & ~m) | (v & m);
            if (r == 0x22F) { g->draws++; if (draw) draw(user, g); }
        }
        c += words;
    }
    return 0;
}
