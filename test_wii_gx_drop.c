/* test_wii_gx_drop.c - a run with 5 textures: the PICA has 3 units, the others become constants, the mean colour. If one is looked up by the normals, that
 * constant is what the run's vertices read (drop_colours; the world map's opened paths were white without it, hardware run 9), and it
 * is remembered between frames (g_drop). Random changes of all it is made of - normals, their array, the matrix, the texture's texels, a
 * new EFB copy into it, the wrap mode - against a reference written from the GX rules. gcc -std=c11 -I. wii_gx.c test_wii_gx_drop.c -lm */
#include <math.h>
#define main cache_main
#include "test_wii_gx_cache.c"
#undef main
static uint8_t got[WII_PICA_STAGES][4]; static int ngot, nunits;
static void see(const WiiPicaState* s) { ngot = s->nstages; nunits = s->ntex; 
    for (int i = 0; i < s->nstages; i++) {
        const WiiPicaStage* t = &s->st[i];
        int a = 0; while (a < 2 && t->src_rgb[a] != 14) a++;                       /* 14: the constant */
        const unsigned op = t->src_rgb[a] == 14 ? t->op_rgb[a] : 0u;               /* PICA: 0 rgb, 2 aaa, 4 rrr, 8 ggg, 12 bbb; odd: one minus it */
        for (unsigned k = 0; k < 3; k++) {
            const uint8_t c = t->konst[op < 2 ? k : op < 4 ? 3u : op / 4 - 1];
            got[i][k] = op & 1 ? (uint8_t)(255 - c) : c;
        }
    }
}
static void d_draw(void* u, const WiiPicaState* s, const WiiPicaVtx* v, unsigned nv, const uint16_t* i, unsigned ni) { (void)u; (void)v; (void)nv; (void)i; (void)ni; see(s); }
static void d_xf(void* u, const WiiPicaState* s, const WiiGxXf* x, const uint8_t* d, unsigned nv, const uint16_t* i, unsigned ni) { (void)u; (void)x; (void)d; (void)nv; (void)i; (void)ni; see(s); }
static uint8_t efb[2][4];                        /* what the EFB copy brings: left half, right half */
static void d_copy(void* u, const WiiGxCopy* c, int drawn)
{
    (void)u;
    if (c->to_xfb || !c->tex || !c->tex->data || !drawn) return;
    static uint8_t lin[32 * 32 * 4];
    for (int i = 0; i < 32 * 32; i++) memcpy(lin + 4 * i, efb[i % 32 >= 16], 4);
    wii_gx_tile_rgba8(lin, 32, 32, c->tex->data, c->tex->w, c->tex->h);
}
static void c565to8(unsigned w, uint8_t p[4])
{
    const unsigned r5 = w >> 11, g6 = w >> 5 & 63, b5 = w & 31;
    p[0] = (uint8_t)(r5 << 3 | r5 >> 2); p[1] = (uint8_t)(g6 << 2 | g6 >> 4); p[2] = (uint8_t)(b5 << 3 | b5 >> 2); p[3] = 255;
}
static int nearest(const int w[3])            /* how far the nearest stage's constant is from it */
{
    int best = 999;
    for (int i = 0; i < ngot; i++) { int d = 0; for (int k = 0; k < 3; k++) if (abs(got[i][k] - w[k]) > d) d = abs(got[i][k] - w[k]); if (d < best) best = d; }
    return best;
}
static void s8n(uint32_t a, int x, int y, int z) { ram[a] = (uint8_t)x; ram[a + 1] = (uint8_t)y; ram[a + 2] = (uint8_t)z; }
int main(void)
{
    static WiiGxBackend be;
    be.draw = d_draw; be.copy = d_copy; be.tex_alloc = be_talloc; be.tex_free = be_tfree; be.xf_alloc = be_alloc; be.xf_draw = d_xf; be.vc_pool = be_pool;
    other_be = &be; setup(1, 3 << 20);
    enum { NV = 4, NRM = 0x48000, T4 = 0x68000, T5 = 0x70000, T6 = 0x78000, STEPS = 20000 };
    /* 5 stages, texture k at stage k: previous + texture */
    bp(0x00, 4u | 4u << 10); bp(0x28, 1u << 6 | 1u << 12 | 1u << 15 | 1u << 18); bp(0x29, 2u | 2u << 3 | 1u << 6 | 3u << 12 | 3u << 15 | 1u << 18);
    bp(0x2A, 4u | 0u << 3 | 1u << 6);            /* the fifth by the first texcoord: its mean */
    for (unsigned k = 0; k < 5; k++) {
        const unsigned prev = k ? 0 : 15;        /* CPREV, or ZERO */
        bp(0xC0 + 2 * k, prev | 15 << 4 | 15 << 8 | 8 << 12 | 1 << 19);                   /* a = texture, b = c = 0, d = previous */
        bp(0xC1 + 2 * k, (k ? 0u : 7u) << 4 | 7 << 7 | 7 << 10 | 4 << 13 | 1 << 19);
        if (k < 3) { bp(0x80 + k, 0); bp(0x88 + k, 31 | 31 << 10 | 4 << 20); bp(0x94 + k, (A_TEX + 0x1000u * k) >> 5); }
    }
    xf1(0x103F, 4); for (unsigned k = 0; k < 3; k++) xf1(0x1040 + k, 5 << 7);
    xf1(0x1043, 1 << 7 | 1 << 2);                /* texcoord 3 from the normal (3 values) */
    xf1(0x1018, 30 << 6 | 30 << 12 | 30 << 18 | 33 << 24);
    cp(0x50, 2 << 9 | 2 << 11); cp(0x70, 1 | 4 << 1 | 1 << 10 | 1 << 21 | 4 << 22 | 1u << 30);      /* + normals: index 8, s8 / 64 */
    cp(0x60, 2); cp(0xA0, A_POS); cp(0xA4, A_TC);
    send();
    float m[2][4] = {{0}}; int nrm[2][8][3]; uint8_t idx[NV]; uint32_t base = 0; unsigned wrap = 0; int from_copy = 0, has_copy = 0, drawn = 0;
    memset(nrm, 0, sizeof nrm);
    uint8_t fifth = 0, tx[2] = {0x1F, 0xE0};                /* the texture in RAM: RGB565, left and right half of one colour each */
    unsigned changed = 0, same_again = 0; uint8_t last[4] = {0};
    for (int st = 0; st < STEPS; st++) {
        unsigned what = st ? rnd() % 12 : 99;
        if (what == 6 && !drawn) what = 7;           /* nothing is drawn yet in this frame: nothing to copy */
        if (what == 11) from_copy ^= has_copy;
        if (what == 4 || what == 9 || what == 10 || (st % 16 == 15 && what != 6)) {      /* RAM textures are looked at once per frame */
            if (what != 9 || !from_copy) { bp(0x49, 0); bp(0x4A, 639 | 455 << 10); bp(0x52, 1 << 14 | 1 << 11); send(); drawn = 0; }
        }
        if (what == 0 || what == 99) for (int b = 0; b < 2; b++) for (int i = 0; i < 8; i++) for (int k = 0; k < 3; k++) nrm[b][i][k] = (int)(rnd() % 128) - 64;
        if (what == 0 || what == 99) for (int b = 0; b < 2; b++) for (int i = 0; i < 8; i++) s8n(NRM + 0x100u * (unsigned)b + 3u * (unsigned)i, nrm[b][i][0], nrm[b][i][1], nrm[b][i][2]);
        if (what == 1 || what == 99) for (int i = 0; i < NV; i++) idx[i] = (uint8_t)(rnd() % 8);
        if (what == 2) base ^= 1;
        if (what == 3 || what == 99) for (int r = 0; r < 2; r++) for (int k = 0; k < 4; k++) m[r][k] = (float)((int)(rnd() % 256) - 128) / 64.0f;
        if (what == 4 || what == 99) {
            if (what == 4) { tx[0] = (uint8_t)rnd(); tx[1] = (uint8_t)rnd(); }
            for (int y = 0; y < 32; y += 4) for (int x = 0; x < 32; x += 4) memset(ram + T4 + (uint32_t)(y * 32 + 4 * x) * 2, tx[x >= 16], 32);
            touch(T4, 2048);
        }
        if (what == 9 && !from_copy) { const uint8_t q = tx[0]; tx[0] = tx[1]; tx[1] = q; }      /* the halves change places: the same mean */
        if (what == 9 && !from_copy) for (int y = 0; y < 32; y += 4) for (int x = 0; x < 32; x += 4) memset(ram + T4 + (uint32_t)(y * 32 + 4 * x) * 2, tx[x >= 16], 32);
        if (what == 9 && !from_copy) touch(T4, 2048);
        if (what == 10 || what == 99) { fifth = (uint8_t)rnd(); memset(ram + T5, fifth, 2048); touch(T5, 2048); }
        if (what == 5) wrap = rnd() % 3;
        if (what == 6 || (what == 9 && from_copy && drawn)) {                          /* a copy into the texture's address */
            if (what == 9) { uint8_t q[4]; memcpy(q, efb[0], 4); memcpy(efb[0], efb[1], 4); memcpy(efb[1], q, 4); }
            else for (int h = 0; h < 2; h++) for (int k = 0; k < 4; k++) efb[h][k] = (uint8_t)rnd();
            bp(0x49, 0); bp(0x4A, 31 | 31 << 10); bp(0x4B, T6 >> 5); bp(0x52, 6 << 4); from_copy = has_copy = 1;
            send();
        }
        bp(0x83, wrap | wrap << 2); bp(0x8B, 31 | 31 << 10 | (from_copy ? 6u : 4u) << 20); bp(0x97, (from_copy ? T6 : T4) >> 5);
        bp(0xA0, 0); bp(0xA8, 31 | 31 << 10 | 4u << 20); bp(0xB4, T5 >> 5);
        cp(0xA1, NRM + 0x100u * base); cp(0xB1, 3);
        for (int r = 0; r < 2; r++) for (int k = 0; k < 4; k++) xf1(33 * 4 + (unsigned)(4 * r + k), fu(m[r][k]));
        w8(0x80); w8(0); w8(NV); for (int i = 0; i < NV; i++) { w8((uint32_t)i); w8(idx[i]); w8((uint32_t)i); }
        ngot = 0; send(); drawn = 1;
        /* the reference: every vertex reads the texture (linear) at matrix * normal, the constant is the mean */
        float sum[4] = {0};
        for (int v = 0; v < NV; v++) {
            const int* n = nrm[base][idx[v]]; const float q[4] = {(float)n[0] / 64, (float)n[1] / 64, (float)n[2] / 64, 1};
            float s = 0, t = 0; for (int k = 0; k < 4; k++) { s += m[0][k] * q[k]; t += m[1][k] * q[k]; }
            (void)t;                              /* every row is the same */
            const float x = s * 32 - 0.5f, x0 = floorf(x);
            for (int e = 0; e < 2; e++) {
                int c = (int)x0 + e;
                if (wrap == 0) c = c < 0 ? 0 : c > 31 ? 31 : c; else if (wrap == 1) c &= 31; else { c &= 63; if (c > 31) c = 63 - c; }
                uint8_t p[4];
                if (from_copy) memcpy(p, efb[c >= 16], 4);
                else c565to8(tx[c >= 16] * 0x101u, p);
                for (int k = 0; k < 4; k++) sum[k] += (e ? x - x0 : 1 - (x - x0)) * p[k];
            }
        }
        int w4[4]; for (int k = 0; k < 4; k++) w4[k] = (int)(sum[k] / NV + 0.5f);
        uint8_t p5[4]; c565to8(fifth * 0x101u, p5);
        const int w5[3] = {p5[0], p5[1], p5[2]}, best = nearest(w4), best5 = nearest(w5);
        CHECK(best5 <= 9, "step %d (change %u): no stage has the fifth's %d %d %d, off by %d", st, what, w5[0], w5[1], w5[2], best5);
        CHECK(ngot && nunits == 3 && best <= 9, "step %d (change %u, %s): no stage has %d %d %d, %d stages, off by %d", st, what, from_copy ? "copy" : "RAM", w4[0], w4[1], w4[2], ngot, best);
        const uint8_t now[4] = {(uint8_t)w4[0], (uint8_t)w4[1], (uint8_t)w4[2], (uint8_t)w4[3]};
        if (memcmp(now, last, 3)) changed++; else same_again++;
        memcpy(last, now, 4);
    }
    CHECK(changed > 200 && same_again > 100, "the colour changed %u times, stayed %u times", changed, same_again);
    printf("left-out textures read by the normals: %u colours, %u times the same again; %d checks, %d failed\n", changed, same_again, checks, fails);
    wii_gx_shutdown();
    return fails != 0;
}
