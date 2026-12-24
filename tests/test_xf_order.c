/* test_xf_order.c - wii_xf_order.h: the triangles stay the same ones with the same corners, the GPU reads less; and through wii_gx.c: a kept run
 * draws the triangles of the game's list, in the game's order where something is blended. gcc test_xf_order.c wii_gx.c -lm */
#include "wii_gx.h"
#include "wii_xf_order.h"
#include "wii_xf_chunk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int checks, failed;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (failed++ < 12) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static uint32_t seed = 9; static uint32_t rnd(uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; }

/* ---- 1. the header alone */
static int cmp_tri(const void* a, const void* b) { return memcmp(a, b, 6); }
static unsigned reads(const uint16_t* ix, unsigned n, unsigned size, unsigned* far)      /* vertices computed with the last `size` kept */
{
    uint16_t q[64]; unsigned have = 0, at = 0, f = 0; int last = -1;
    *far = 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned k = 0;
        while (k < have && q[k] != ix[i]) k++;
        if (k < have) continue;
        q[at] = ix[i]; at = (at + 1) % size; if (have < size) have++;
        f++; if (abs((int)ix[i] - last) > 4) ++*far;
        last = ix[i];
    }
    return f;
}
static WiiXfOrder ord;
#define MOST 30000u
static uint16_t a[MOST], b[MOST], c[MOST], perm[MOST], map[65536];
static void test_header(void)
{
    unsigned long before = 0, after = 0, fb = 0, fa = 0;
    for (int r = 0; r < 3000; r++) {
        unsigned n = 0, nv;
        const int kind = (int)rnd(4);
        if (kind < 2) {                          /* a grid as strips, joined by triangles without area, vertices numbered anywhere */
            const unsigned w = 2 + rnd(r % 50 == 0 ? 60 : 14), h = 2 + rnd(r % 50 == 0 ? 60 : 14), step = kind ? 1 : 1 + rnd(3), shift = rnd(50);
            nv = w * h * step + shift;
            for (unsigned y = 0; y + 1 < h; y++) for (unsigned x = 0; x + 1 < w; x++) {
                const uint16_t p = (uint16_t)((y * w + x) * step + shift), q = (uint16_t)((y * w + x + 1) * step + shift), s = (uint16_t)(((y + 1) * w + x) * step + shift), t = (uint16_t)(((y + 1) * w + x + 1) * step + shift);
                const uint16_t two[9] = {p, s, q, q, s, t, t, q, t};
                memcpy(a + n, two, 18); n += rnd(5) ? 6 : 9;
            }
        } else {                                 /* any triangles at all */
            nv = 1 + rnd(kind == 2 ? 20 : 3000);
            n = 3 * rnd(400);
            for (unsigned i = 0; i < n; i++) a[i] = (uint16_t)rnd(nv);
        }
        if (n > MOST) continue;
        /* reference: the triangles with an area */
        unsigned m = 0;
        for (unsigned i = 0; i < n; i += 3) if (a[i] != a[i + 1] && a[i] != a[i + 2] && a[i + 1] != a[i + 2]) { memcpy(b + m, a + i, 6); m += 3; }
        CHECK(wii_xf_solid(a, n) == m && !memcmp(a, b, m * 2), "round %d: triangles with an area", r);
        if (!m) continue;
        wii_xf_fans(a, m, nv, &ord);
        memcpy(c, a, m * 2);
        memcpy(map, b, m * 2); qsort(map, m / 3, 6, cmp_tri); qsort(c, m / 3, 6, cmp_tri);
        CHECK(!memcmp(map, c, m * 2), "round %d: other triangles after wii_xf_fans", r);
        memcpy(c, a, m * 2);
        memset(map, 0, sizeof map);
        const unsigned used = wii_xf_renumber(a, m, nv, perm, map);
        unsigned next = 0, bad = 0;
        for (unsigned i = 0; i < m; i++) { if (a[i] == next) next++; else if (a[i] > next) bad++; bad += a[i] >= used || perm[a[i]] != c[i]; }
        CHECK(!bad && next == used, "round %d: %u wrong numbers, %u of %u vertices", r, bad, next, used);
        if (kind < 2) { unsigned f1, f2; before += reads(b, m, 16, &f1); after += reads(a, m, 16, &f2); fb += f1; fa += f2; }
    }
    CHECK(after < before * 9 / 10 && fa < fb / 2, "grids: %lu vertices computed (%lu before), %lu from elsewhere (%lu)", after, before, fa, fb);
    printf("order of triangles: grids %lu vertices computed instead of %lu, %lu of them read from elsewhere instead of %lu\n", after, before, fa, fb);
    /* the limits: nothing is done, nothing written behind */
    static uint16_t big[WII_XF_ORDER_MOST + 6];
    for (unsigned i = 0; i < WII_XF_ORDER_MOST + 3; i++) big[i] = (uint16_t)(WII_XF_ORDER_MOST / 3 - i / 3 + i % 3);
    static uint16_t was[WII_XF_ORDER_MOST + 6]; memcpy(was, big, sizeof was);
    wii_xf_fans(big, WII_XF_ORDER_MOST + 3, 8000, &ord); CHECK(!memcmp(was, big, sizeof was), "more indices than there is room for");
    wii_xf_fans(big, 300, WII_XF_ORDER_VERTS + 1, &ord); CHECK(!memcmp(was, big, sizeof was), "more vertices than there is room for");
    for (unsigned i = 0; i < WII_XF_ORDER_MOST; i++) big[i] = (uint16_t)rnd(WII_XF_ORDER_VERTS);
    memcpy(was, big, sizeof was);
    wii_xf_fans(big, WII_XF_ORDER_MOST, WII_XF_ORDER_VERTS, &ord);
    qsort(big, WII_XF_ORDER_MOST / 3, 6, cmp_tri); qsort(was, WII_XF_ORDER_MOST / 3, 6, cmp_tri); CHECK(!memcmp(was, big, sizeof was), "as many as there is room for");
}

/* ---- 2. through the vertex cache */
#define RAM 0x400000u
#define A_POS 0x100000u
#define A_DL 0x200000u
static uint8_t ram[RAM];
static const uint8_t* ram_fn(uint32_t x, uint32_t n) { x &= 0x3FFFFFFF; return x < RAM && n <= RAM - x ? ram + x : NULL; }
static uint8_t S[1 << 14]; static size_t sn;
static void w8(uint32_t v) { S[sn++] = (uint8_t)v; }
static void w16(uint32_t v) { w8(v >> 8); w8(v); }
static void w32(uint32_t v) { w16(v >> 16); w16(v); }
static void wf(float f) { uint32_t u; memcpy(&u, &f, 4); w32(u); }
static void bp(unsigned r, uint32_t v) { w8(0x61); w32(r << 24 | (v & 0xFFFFFF)); }
static void cp(unsigned r, uint32_t v) { w8(8); w8(r); w32(v); }
static void xf(unsigned x, const float* f, unsigned n) { w8(0x10); w32((n - 1) << 16 | x); for (unsigned i = 0; i < n; i++) wf(f[i]); }
static void xf1(unsigned x, uint32_t v) { w8(0x10); w32(x); w32(v); }
static void flush(void) { wii_gx_run(S, sn); sn = 0; }
#define TRIS 4096
typedef struct { int n, nv; float t[TRIS][9]; } Drawn;           /* triangles by the places of their corners */
static Drawn got[2]; static Drawn* to; static int runs, plain;
static uint8_t mem[1 << 18]; static uint16_t ind[1 << 15]; static uint8_t* pool; static size_t pool_size = 1u << 18;
static int be_begin(void* u) { (void)u; return 1; }
static void be_draw(void* u, const WiiPicaState* st, const WiiPicaVtx* v, unsigned nv, const uint16_t* i, unsigned ni) { (void)u; (void)st; (void)v; (void)nv; (void)i; (void)ni; plain++; }
static void be_copy(void* u, const WiiGxCopy* q, int drawn) { (void)u; (void)q; (void)drawn; }
static uint8_t* be_xalloc(void* u, unsigned bytes, unsigned n, uint16_t** i) { (void)u; if (bytes > sizeof mem || n > sizeof ind / 2) return NULL; *i = ind; return mem; }
static uint8_t* be_pool(void* u, size_t* n) { (void)u; *n = pool_size; return pool; }
static void be_xdraw(void* u, const WiiPicaState* st, const WiiGxXf* x, const uint8_t* data, unsigned nv, const uint16_t* idx, unsigned ni)
{
    (void)u; (void)st;
    runs++; to->nv = (int)nv;
    const WiiGxXfInput* in = &x->in[WII_GX_XF_POS];
    CHECK(in->cnt == 3 && in->fmt == WII_GX_XF_FLOAT && ni / 3 <= TRIS, "%u indices", ni);
    for (unsigned i = 0; i + 3 <= ni; i += 3) {
        float* o = to->t[to->n];
        int same = 0;
        for (int k = 0; k < 3; k++) { CHECK(idx[i + (unsigned)k] < nv, "index %u of %u", idx[i + (unsigned)k], nv); memcpy(o + 3 * k, data + in->off + (size_t)idx[i + (unsigned)k] * in->stride, 12); }
        for (int k = 0; k < 3; k++) same |= !memcmp(o + 3 * k, o + 3 * ((k + 1) % 3), 12);
        if (!same) to->n++;                      /* (those without an area may be sent or not) */
    }
    if (x->nchunk) CHECK(x->nchunk == wii_xf_chunk_count(ni), "%u parts for %u indices", x->nchunk, ni);
}
static int cmp36(const void* p, const void* q) { return memcmp(p, q, 36); }
static void test_runs(void)
{
    pool = malloc(1u << 18);
    int blended = 0, moved = 0; unsigned long hits = 0, v0 = 0, v1 = 0; size_t p0 = 0, p1 = 0;
    for (int round = 0; round < 300; round++) {
        const unsigned w = 3 + rnd(12), h = 3 + rnd(12);
        for (unsigned v = 0; v < w * h; v++) for (int k = 0; k < 3; k++) { const float f = k == 0 ? (float)(v % w) : k == 1 ? (float)(v / w) : -2.0f - (float)rnd(100) / 100.0f; uint32_t u; memcpy(&u, &f, 4); for (int e = 0; e < 4; e++) ram[A_POS + v * 12 + (unsigned)k * 4 + (unsigned)e] = (uint8_t)(u >> (24 - 8 * e)); }
        /* a display list: a strip for every row, some triangles, indexed */
        sn = 0;
        for (unsigned y = 0; y + 1 < h; y++) { w8(0x98); w16(2 * w); for (unsigned x = 0; x < w; x++) { w16(y * w + x); w16((y + 1) * w + x); } }
        w8(0x90); w16(12); for (int i = 0; i < 12; i++) w16(rnd(w * h));
        while (sn & 31) w8(0);
        const unsigned len = (unsigned)sn; memcpy(ram + A_DL, S, len); sn = 0;
        const int kind = (int)rnd(4);            /* 0, 1: nearest wins; 2: blended; 3: no depth written */
        for (int way = 0; way < 2; way++) {
            WiiGxBackend be; memset(&be, 0, sizeof be);
            be.frame_begin = be_begin; be.draw = be_draw; be.copy = be_copy; be.xf_alloc = be_xalloc; be.xf_draw = be_xdraw; be.vc_pool = be_pool;
            wii_gx_opt_vcache = 1; wii_gx_ram_reported = 1; wii_gx_opt_skip = 0; wii_gx_opt_order = way;
            wii_gx_init(&be, ram_fn, 1u << 20);
            for (int f = 0; f < 6; f++) {
                static const float mv[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, vp[6] = {320, -228, 16777215, 662, 570, 16777215}, pr[6] = {2, 0, 2, 0, -1, -1};
                cp(0x50, 3u << 9); cp(0x60, 0); cp(0x70, 1 | 4u << 1); cp(0x80, 0); cp(0x90, 0); cp(0xA0, A_POS); cp(0xB0, 12);
                xf(0, mv, 12); xf(0x101A, vp, 6); xf(0x1020, pr, 6); xf1(0x1026, 1); xf1(0x1018, 0); xf1(0x1009, 1); xf1(0x100C, 0xFFFFFFFFu); xf1(0x100E, 0); xf1(0x1010, 0); xf1(0x103F, 0); xf1(0x1005, 1);
                bp(0x00, 1u << 4); bp(0x28, 7 << 3 | 7 << 7); bp(0xC0, 0x08AFFF); bp(0xC1, 0x08BFF0);
                bp(0x20, 342 << 12 | 342); bp(0x21, (342 + 639) << 12 | (342 + 455)); bp(0x59, 342 >> 1 << 10 | 342 >> 1);
                bp(0x43, 0); bp(0x4F, 0); bp(0x50, 0); bp(0x51, 0xFFFFFF); bp(0xF3, 0x3F0000);
                for (int again = 0; again < 2; again++) {        /* the same list in the other state too: each its own order */
                    const int bl = (kind == 2) ^ again, nz = kind == 3 && !again;
                    bp(0x40, nz ? 7 : 0x17); bp(0x41, bl ? 0x18 | 1 | 4u << 8 | 5u << 5 : 0x18);
                    to = &got[way]; to->n = 0; runs = 0;
                    w8(0x40); w32(0x80000000u + A_DL); w32(len); flush();
                    if (!f) continue;
                    CHECK(runs == 1 && !plain, "round %d: %d runs, %d not by the GPU's transform", round, runs, plain);
                    /* what the list says */
                    static Drawn want; want.n = 0;
                    #define P(v) do { for (int k_ = 0; k_ < 3; k_++) { uint32_t u_ = 0; for (int e_ = 0; e_ < 4; e_++) u_ = u_ << 8 | ram[A_POS + (v) * 12 + (unsigned)k_ * 4 + (unsigned)e_]; memcpy(&o[at++], &u_, 4); } } while (0)
                    #define TRI(p, q, s) do { if ((p) != (q) && (p) != (s) && (q) != (s)) { float* o = want.t[want.n++]; int at = 0; P(p); P(q); P(s); } } while (0)
                    for (unsigned y = 0; y + 1 < h; y++) for (unsigned i = 0; i + 2 < 2 * w; i++) {
                        #define ROW(i) ((y + ((i) & 1)) * w + (i) / 2)
                        if (i & 1) TRI(ROW(i + 1), ROW(i), ROW(i + 2)); else TRI(ROW(i), ROW(i + 1), ROW(i + 2));
                    }
                    const uint8_t* l = ram + A_DL + (h - 1) * (3 + 4 * w) + 3;
                    for (int i = 0; i < 12; i += 3) { const unsigned p = l[2 * i] << 8 | l[2 * i + 1], q = l[2 * i + 2] << 8 | l[2 * i + 3], s = l[2 * i + 4] << 8 | l[2 * i + 5]; TRI(p, q, s); }
                    /* the corners may start anywhere, but go round the same way */
                    for (int s = 0; s < 2; s++) { Drawn* d = s ? &want : to; for (int i = 0; i < d->n; i++) { float* o = d->t[i]; int b0 = 0; for (int k = 1; k < 3; k++) if (memcmp(o + 3 * k, o + 3 * b0, 12) < 0) b0 = k; float n9[9]; for (int k = 0; k < 9; k++) n9[k] = o[(3 * b0 + k) % 9]; memcpy(o, n9, 36); } }
                    CHECK(to->n == want.n, "round %d frame %d: %d triangles, not %d", round, f, to->n, want.n);
                    const int in_order = to->n == want.n && !memcmp(to->t, want.t, (size_t)want.n * 36);
                    if (bl || nz || !way) { CHECK(in_order, "round %d frame %d: blended, but in another order", round, f); blended++; }
                    else { moved += !in_order; qsort(to->t, (size_t)to->n, 36, cmp36); qsort(want.t, (size_t)want.n, 36, cmp36); CHECK(to->n == want.n && !memcmp(to->t, want.t, (size_t)want.n * 36), "round %d frame %d: other triangles", round, f); }
                    if (f == 5) { if (way) v1 += (unsigned)to->nv; else v0 += (unsigned)to->nv; }
                }
                bp(0x49, 0); bp(0x4A, 639 | 455 << 10); bp(0x52, 1u << 14 | 1u << 11); flush();
            }
            hits += wii_gx_stats()->vc_hits;
            if (way) p1 += wii_gx_stats()->vc_pool_used; else p0 += wii_gx_stats()->vc_pool_used;
            CHECK(!wii_gx_stats()->vc_stale, "said to have changed without a report");
            wii_gx_shutdown();
        }
    }
    /* (every list is drawn in both states here: kept twice with an order of its own, once without) */
    CHECK(blended > 1000 && moved > 500 && hits > 2000 && v1 * 10 < v0 * 7 && p1 < p0 * 3 / 2, "not reached: %d in order, %d moved, %lu from the cache, %lu vertices (%lu before), pool %zu (%zu)", blended, moved, hits, v1, v0, p1, p0);
    printf("kept runs: %d in the game's order, %d in another one, %lu from the cache; %lu vertices instead of %lu, %zu KB of the pool instead of %zu\n", blended, moved, hits, v1, v0, p1 >> 10, p0 >> 10);
}
int main(void) { test_header(); test_runs(); printf("wii_xf_order: %d checks, %d failed\n", checks, failed); return failed != 0; }
