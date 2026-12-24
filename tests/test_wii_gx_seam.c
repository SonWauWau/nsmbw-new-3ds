/* test_wii_gx_seam.c - when a texture that repeats may read its smaller levels (CIA 45): wii_gx_seams against a reference, and whole draws
 * (display lists, with and without the vertex cache) against the texture coordinates the CPU path computes for the same vertices: a run is sent
 * clamped with the smaller levels only if every coordinate stays in the texture, and always if the matrix leaves the axes alone; the next run
 * of the same state has its own answer. gcc test_wii_gx_seam.c wii_gx.c -lm */
#include "wii_gx.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int checks, failed;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (failed++ < 12) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static uint32_t seed = 5; static uint32_t rnd(uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; }

/* ---- 1. seams */
static unsigned ref_seams(const uint8_t* p, int w, int h)
{
    unsigned m = 0;
    const int n = 4;
    for (int v = 0; v < 2; v++) for (int k = 0; k < 4; k++) {
        const int along = v ? w : h, over = v ? h : w, far = (over + n - 1) / n * n - n;
        for (int i = 0; i < along; i += n) {
            int s[2] = {0, 0};
            for (int e = 0; e < 2; e++) for (int a = 0; a < n; a++) for (int b = 0; b < n; b++) {
                int x = v ? i + a : e * far + a, y = v ? e * far + b : i + b;
                if (x > w - 1) x = w - 1;
                if (y > h - 1) y = h - 1;
                s[e] += p[4 * (y * w + x) + k];
            }
            if (abs(s[0] / 16 - s[1] / 16) > WII_GX_SEAM_TOL) m |= (k == 3 ? 5u : 4u) << v;
        }
    }
    return m;
}
static void test_seams(void)
{
    static uint8_t p[4 * 128 * 128];
    int kind[16] = {0};
    for (int r = 0; r < 4000; r++) {
        const int w = 1 << rnd(8), h = rnd(4) ? 1 << rnd(8) : 1 + (int)rnd(128);
        const uint8_t base[4] = {(uint8_t)rnd(256), (uint8_t)rnd(256), (uint8_t)rnd(256), (uint8_t)rnd(256)};
        const int noise = (int)rnd(3) * 6;
        for (int i = 0; i < w * h * 4; i++) { const int v = base[i & 3] + (noise ? (int)rnd((uint32_t)noise) - noise / 2 : 0); p[i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }
        if (rnd(4)) {                            /* one side is another, in some channel; or the middle, which must not count */
            const int side = (int)rnd(5), k = (int)rnd(4), d = 4 + (int)rnd(60), from = (int)rnd(128);
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++)
                if ((side == 0 && x < 4 && y >= from) || (side == 1 && x >= w - 4 && y >= from) || (side == 2 && y < 4 && x >= from) || (side == 3 && y >= h - 4 && x >= from) || (side == 4 && x >= 4 && x < w - 4 && y >= 4 && y < h - 4))
                    p[4 * (y * w + x) + k] = (uint8_t)(p[4 * (y * w + x) + k] + d);
        }
        const unsigned a = wii_gx_seams(p, (unsigned)w, (unsigned)h), b = ref_seams(p, w, h);
        CHECK(a == b, "%dx%d: seams %X, not %X", w, h, a, b);
        kind[b]++;
    }
    CHECK(kind[0] > 200 && kind[4] > 50 && kind[8] > 50 && kind[5] > 20 && kind[10] > 20, "kinds of seams: %d %d %d %d %d", kind[0], kind[4], kind[8], kind[5], kind[10]);
}

/* ---- 2. draws */
#define RAM 0x800000u
#define A_TEX 0x100000u
#define A_DL 0x200000u
static uint8_t ram[RAM];
static const uint8_t* ram_fn(uint32_t a, uint32_t n) { a &= 0x3FFFFFFF; return a < RAM && n <= RAM - a ? ram + a : NULL; }
static uint8_t S[1 << 16]; static size_t sn;
static void w8(uint32_t v) { S[sn++] = (uint8_t)v; }
static void w16(uint32_t v) { w8(v >> 8); w8(v); }
static void w32(uint32_t v) { w16(v >> 16); w16(v); }
static void wf(float f) { uint32_t u; memcpy(&u, &f, 4); w32(u); }
static void bp(unsigned r, uint32_t v) { w8(0x61); w32(r << 24 | (v & 0xFFFFFF)); }
static void cp(unsigned r, uint32_t v) { w8(8); w8(r); w32(v); }
static void xf(unsigned a, const float* f, unsigned n) { w8(0x10); w32((n - 1) << 16 | a); for (unsigned i = 0; i < n; i++) wf(f[i]); }
static void xf1(unsigned a, uint32_t v) { w8(0x10); w32(a); w32(v); }
static void flush(void) { wii_gx_run(S, sn); sn = 0; }

typedef struct { uint8_t small, s, t, levels, lin, z, cut, ntex; unsigned seam; } Seen;
static Seen seen[2][64]; static int nseen, way, frame_no, plain;
static struct { unsigned mode, blend, plainmat, list; } want[64];
static uint8_t mem[1 << 18]; static uint16_t ind[1 << 14]; static uint8_t* pool;
static int be_begin(void* u) { (void)u; return 1; }
static void be_draw(void* u, const WiiPicaState* st, const WiiPicaVtx* v, unsigned nv, const uint16_t* i, unsigned ni) { (void)u; (void)st; (void)v; (void)nv; (void)i; (void)ni; plain++; }
static void be_copy(void* u, const WiiGxCopy* c, int drawn) { (void)u; (void)c; (void)drawn; }
static void* be_tmips(void* u, unsigned w, unsigned h, unsigned f, unsigned lv, uint8_t** d) { (void)u; return *d = malloc(wii_gx_mip_bytes(f, w, h, lv)); }
static void* be_talloc(void* u, unsigned w, unsigned h, unsigned f, uint8_t** d) { return be_tmips(u, w, h, f, 0, d); }
static void be_tfree(void* u, void* p) { (void)u; free(p); }
static uint8_t* be_xalloc(void* u, unsigned bytes, unsigned n, uint16_t** i) { (void)u; if (bytes > sizeof mem || n > sizeof ind / 2) return NULL; *i = ind; return mem; }
static uint8_t* be_pool(void* u, size_t* n) { (void)u; *n = 1u << 20; return pool; }
static void be_xdraw(void* u, const WiiPicaState* st, const WiiGxXf* x, const uint8_t* data, unsigned nv, const uint16_t* idx, unsigned ni)
{
    (void)u; (void)x; (void)data; (void)nv; (void)idx; (void)ni;
    if (nseen >= 64) { nseen++; return; }
    const WiiPicaTexUnit* t = &st->tex[0];
    Seen* o = &seen[way][nseen++];
    memset(o, 0, sizeof *o);
    o->small = t->small; o->s = t->wrap_s; o->t = t->wrap_t; o->levels = t->tex->levels; o->lin = t->linear; o->z = st->ztest_on; o->cut = st->blend_on || st->atest_on; o->ntex = (uint8_t)st->ntex; o->seam = t->tex->seam;
}
static int by[3], loose, levelled;
/* called right after be_xdraw with the CPU path's vertices */
static void on_xf(const WiiGxXf* x, const uint8_t* data, unsigned nv, const uint16_t* idx, unsigned ni, const WiiPicaVtx* v)
{
    (void)x; (void)data; (void)idx; (void)ni;
    const int k = nseen - 1;
    if (k < 0 || k >= 64) return;
    const Seen* o = &seen[way][k];
    const unsigned m = want[k].mode;
    static const uint8_t wrap[3] = {PICA_WRAP_CLAMP, PICA_WRAP_REPEAT, PICA_WRAP_MIRROR};
    unsigned seam = o->seam;
    if (want[k].blend == 2) seam >>= 2;          /* one + one */
    const unsigned bad = ((m & 3) == 1 && (seam & 1) ? 1u : 0u) | ((m >> 2 & 3) == 1 && (seam & 2) ? 2u : 0u);
    CHECK(o->ntex == 1, "%d textures", o->ntex);
    if (!o->lin || !o->z || !o->cut || !bad) {   /* as the state says */
        CHECK(o->small == (o->lin && o->z), "draw %d: small %d, linear %d, z %d, cut-out %d, bad %u", k, o->small, o->lin, o->z, o->cut, bad);
        CHECK(o->s == wrap[m & 3] && o->t == wrap[m >> 2 & 3], "draw %d: wrap %d %d, mode %X", k, o->s, o->t, m & 15);
        by[0]++; return;
    }
    const float tol = 0.5f / 32.0f;
    float out = 0;                               /* how far a coordinate leaves the texture */
    for (unsigned i = 0; i < nv; i++) for (unsigned a = 0; a < 2; a++) {
        if (!(bad >> a & 1)) continue;
        const float c = v[i].tc[0][a];           /* rows are flipped by the backend, not here */
        out = fmaxf(out, fmaxf(-c, c - 1.0f));
    }
    if (o->small) {
        CHECK(out <= tol + 1e-3f, "draw %d: read once, but a coordinate is %g outside", k, out);
        CHECK(o->s == (bad & 1 ? PICA_WRAP_CLAMP : wrap[m & 3]) && o->t == (bad & 2 ? PICA_WRAP_CLAMP : wrap[m >> 2 & 3]), "draw %d: wrap %d %d, mode %X, bad %u", k, o->s, o->t, m & 15, bad);
        by[1]++;
    } else {
        CHECK(o->s == wrap[m & 3] && o->t == wrap[m >> 2 & 3], "draw %d: repeats, but wrap %d %d, mode %X", k, o->s, o->t, m & 15);
        if (want[k].plainmat) CHECK(out > tol - 1e-3f, "draw %d: every coordinate lies in it (%g), but it is not said", k, out);
        else loose += out <= tol - 1e-3f;
        by[2]++;
    }
}
static unsigned make_list(uint32_t at, float lo, float hi)           /* a strip of quads: position 3 floats, texcoord 2 floats */
{
    const unsigned nv = 4 * (1 + rnd(5));
    const size_t keep = sn;
    w8(0x80); w16(nv);
    for (unsigned i = 0; i < nv; i++) {
        wf((float)rnd(100) / 100.0f - 0.5f); wf((float)rnd(100) / 100.0f - 0.5f); wf(-2.0f);
        for (int a = 0; a < 2; a++) wf(lo + (hi - lo) * (float)rnd(1001) / 1000.0f);
    }
    while ((sn - keep) & 31) w8(0);
    const unsigned n = (unsigned)(sn - keep);
    memcpy(ram + at, S + keep, n); sn = keep;
    return n;
}
static void test_draws(void)
{
    pool = malloc(1u << 20);
    unsigned long hits = 0; int all = 0;
    for (int round = 0; round < 400; round++) {
        /* four textures of 32 x 32 RGB5A3: all alike / another alpha in the last rows / columns / another colour in the last rows */
        for (int t = 0; t < 4; t++) for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) {
            uint16_t v = 0x3456;                 /* alpha 3 of 7 */
            if (t == 1 && y >= 28) v = 0x7456;
            if (t == 2 && x >= 28) v = 0x7456;
            if (t == 3 && y >= 28) v = 0x3F56;
            uint8_t* p = ram + A_TEX + 0x1000u * (unsigned)t + (((unsigned)y / 4 * 8 + (unsigned)x / 4) * 16 + (unsigned)(y & 3) * 4 + (unsigned)(x & 3)) * 2;
            p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v;
        }
        unsigned len[16];
        for (int l = 0; l < 16; l++) {
            static const float r[5][2] = {{0, 1}, {0.001f, 0.999f}, {-0.01f, 1.01f}, {0, 2}, {-0.4f, 0.5f}};
            const int k = (int)rnd(5);
            len[l] = make_list(A_DL + 0x1000u * (unsigned)l, r[k][0], r[k][1]);
        }
        const uint32_t keep = seed;
        const int frames = 5;
        for (way = 0; way < 2; way++) {          /* 0: every run converted, looked at with the CPU's vertices; 1: from the vertex cache */
            WiiGxBackend be; memset(&be, 0, sizeof be);
            be.frame_begin = be_begin; be.draw = be_draw; be.copy = be_copy; be.tex_alloc = be_talloc; be.tex_alloc_mips = be_tmips; be.tex_free = be_tfree;
            be.xf_alloc = be_xalloc; be.xf_draw = be_xdraw; be.vc_pool = be_pool;
            wii_gx_opt_vcache = way; wii_gx_ram_reported = way; wii_gx_opt_skip = 0;
            wii_gx_debug_xf = way ? NULL : on_xf;
            wii_gx_init(&be, ram_fn, 8u << 20);
            for (frame_no = 0; frame_no < frames; frame_no++) {
                seed = keep; nseen = 0;
                static const float mv[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, vp[6] = {320, -228, 16777215, 662, 570, 16777215}, pr[6] = {2, 0, 2, 0, -1, -1};
                cp(0x50, 1u << 9); cp(0x60, 1); cp(0x70, 1 | 4u << 1 | 1u << 21 | 4u << 22); cp(0x80, 0); cp(0x90, 0);
                xf(0, mv, 12); xf(0x101A, vp, 6); xf(0x1020, pr, 6); xf1(0x1026, 1); xf1(0x1018, 30u << 6);
                xf1(0x1009, 1); xf1(0x100C, 0xFFFFFFFFu); xf1(0x100E, 0); xf1(0x1010, 0); xf1(0x103F, 1); xf1(0x1005, 1);
                bp(0x00, 1 | 1u << 4); bp(0x28, 0 | 0 << 3 | 1 << 6); bp(0xC0, 0x08FFF8); bp(0xC1, 0x08FFC0);
                bp(0x20, 342 << 12 | 342); bp(0x21, (342 + 639) << 12 | (342 + 455)); bp(0x59, 342 >> 1 << 10 | 342 >> 1);
                bp(0x43, 0); bp(0x4F, 0); bp(0x50, 0); bp(0x51, 0xFFFFFF); bp(0xF3, 0x3F0000);
                const int n = 20;
                for (int d = 0; d < n; d++) {
                    static unsigned tex, mode, blend, kind; static float m[12], post[12];
                    if (!d || rnd(3)) {          /* else: the state of the run before, another list */
                        tex = rnd(4); mode = rnd(3) | rnd(3) << 2; blend = rnd(4); kind = rnd(5);
                        const float s = rnd(2) ? 1.0f : 0.5f, o = rnd(2) ? 0.0f : 0.25f, id[12] = {s, 0, 0, o, 0, s, 0, 0, 0, 0, 1, 0}, turn[12] = {0.5f, 0.5f, 0, o, -0.5f, 0.5f, 0, 0.5f, 0, 0, kind == 2 ? 2.0f : 1.0f, 0};
                        memcpy(m, kind < 1 || kind > 2 ? id : turn, sizeof m);
                        if (kind == 2) { m[0] = m[5] = 1.0f; m[1] = m[4] = 0; m[3] *= 2; m[7] = 0; }           /* q = 2: halves it */
                        const float two[12] = {kind == 4 ? 2.0f : 1.0f, 0, 0, 0, 0, kind == 4 ? -1.0f : 1.0f, 0, kind == 4 ? 1.0f : 0.0f, 0, 0, 1, 0};
                        memcpy(post, two, sizeof post);
                        const int filter = rnd(8) != 0, z = rnd(8) != 0;
                        bp(0x80, mode | (filter ? 1u << 4 : 0) | (filter ? 1u << 7 : 0)); bp(0x88, 31 | 31 << 10 | 5 << 20); bp(0x94, (A_TEX + 0x1000u * tex) >> 5);
                        bp(0x40, z ? 0x17 : 0x16); bp(0x41, blend == 0 ? 0x18 : blend == 2 ? 0x18 | 1 | 1u << 8 | 1u << 5 : 0x18 | 1 | 4u << 8 | 5u << 5);
                        bp(0xF3, blend == 3 ? 0x80 | 6 << 16 | 7 << 19 : 0x3F0000);
                        xf(30 * 4, m, 12); xf1(0x1040, 5u << 7 | (kind == 2 ? 2u : 0u));
                        xf1(0x1012, kind == 4); xf1(0x1050, 0); if (kind == 4) xf(0x500, post, 12);
                    }
                    if (d < 64) { want[d].mode = mode; want[d].blend = blend; want[d].plainmat = kind != 1; }
                    const unsigned l = rnd(16);
                    w8(0x40); w32(0x80000000u + A_DL + 0x1000u * l); w32(len[l]);
                    w8(0); flush();
                    CHECK(nseen == d + 1, "frame %d run %d: %d runs seen", frame_no, d, nseen);
                    if (frame_no >= 2 && nseen == d + 1) { const Seen* o = &seen[way][d]; if (o->small) { CHECK(o->levels == 2, "frame %d: may read smaller levels, has %d", frame_no, o->levels); levelled++; } }
                }
                bp(0x49, 0); bp(0x4A, 639 | 455 << 10); bp(0x52, 1u << 14 | 1u << 11); flush();
                all += n;
            }
            CHECK(!plain, "%d runs not by the GPU's transform", plain); plain = 0;
            hits += wii_gx_stats()->vc_hits;
            wii_gx_shutdown();
        }
        CHECK(!memcmp(seen[0], seen[1], sizeof seen[0][0] * 20), "round %d: from the vertex cache other states than converted anew", round);
    }
    wii_gx_debug_xf = NULL;
    CHECK(by[0] > 5000 && by[1] > 1000 && by[2] > 1000 && levelled > 10000 && hits > 5000, "not reached: %d by the state, %d once, %d again and again, %d with levels, %lu from the cache", by[0], by[1], by[2], levelled, hits);
    printf("smaller levels of textures that repeat: %d runs, %d decided by the state, %d show it once, %d do not (%d a turned one that could), %lu from the vertex cache\n", all, by[0], by[1], by[2], loose, hits);
}
int main(void)
{
    test_seams();
    test_draws();
    printf("seams: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
