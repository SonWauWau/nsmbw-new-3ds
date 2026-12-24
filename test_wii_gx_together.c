/* test_wii_gx_together.c - the vertex data of a draw with the values of a vertex together (wii_gx_opt_together) holds what the separate arrays
 * hold: random vertex formats, direct and indexed, one or two units, sources texcoord / normal / position. gcc test_wii_gx_together.c wii_gx.c -lm */
#include "wii_gx.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int checks, failed;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (failed++ < 12) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
#define RAM 0x800000u
#define SHEET 0x100000u
static uint8_t ram[RAM];
static uint32_t seed = 7; static uint32_t rnd(void) { seed = seed * 1664525u + 1013904223u; return seed >> 8; }
static uint8_t mem[1 << 20]; static uint16_t ind[1 << 16];
typedef struct { WiiGxXf x; unsigned nv, ni; uint8_t data[1 << 18]; uint16_t idx[4096]; int n, plain; } Got;
static Got got[2]; static Got* to;
static int be_begin(void* u) { (void)u; return 1; }
static void be_draw(void* u, const WiiPicaState* st, const WiiPicaVtx* v, unsigned nv, const uint16_t* i, unsigned ni) { (void)u; (void)st; (void)v; (void)nv; (void)i; (void)ni; to->plain++; }
static void be_copy(void* u, const WiiGxCopy* c, int drawn) { (void)u; (void)c; (void)drawn; }
static void* be_talloc(void* u, unsigned w, unsigned h, unsigned f, uint8_t** d) { (void)u; return *d = malloc(wii_gx_pica_bytes(f, w, h)); }
static void be_tfree(void* u, void* p) { (void)u; free(p); }
static void be_upload(void* u, void* p) { (void)u; (void)p; }
static size_t mem_at; static unsigned asked;
static uint8_t* be_xalloc(void* u, unsigned bytes, unsigned n, uint16_t** i) { (void)u; if (mem_at + bytes > sizeof mem || n > 65536) return NULL; uint8_t* p = mem + mem_at; mem_at += (bytes + 15u) & ~15u; asked = bytes; memset(p, 0xEE, bytes); *i = ind; return p; }
static void be_xdraw(void* u, const WiiPicaState* st, const WiiGxXf* x, const uint8_t* data, unsigned nv, const uint16_t* idx, unsigned ni)
{
    (void)u; (void)st;
    to->n++; to->x = *x; to->nv = nv; to->ni = ni;
    CHECK(asked <= sizeof to->data && ni <= 4096, "size");
    memcpy(to->data, data, asked); memcpy(to->idx, idx, ni * 2);
}
static const uint8_t* ram_fn(uint32_t a, uint32_t n) { a &= 0x3FFFFFFF; return a < RAM && n <= RAM - a ? ram + a : NULL; }

/* ---- stream */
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
static void setup(void)
{
    static const float mv[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, vp[6] = {320, -228, 16777215, 662, 570, 16777215}, pr[6] = {2, 0, 2, 0, -1, -1};
    cp(0x50, 1u << 9 | 1u << 13); cp(0x60, 1); cp(0x70, 1 | 4u << 1 | 1u << 13 | 5u << 14 | 1u << 21 | 4u << 22); cp(0x80, 0); cp(0x90, 0);
    xf(0, mv, 12); xf(0x101A, vp, 6); xf(0x1020, pr, 6); xf1(0x1026, 1); xf1(0x1018, 60u << 6 & 0xFFF); xf(60 * 4, mv, 12);
    xf1(0x1009, 1); xf1(0x100E, 1); xf1(0x1010, 1); xf1(0x103F, 1); xf1(0x1040, 5u << 7); xf1(0x1005, 1);
    bp(0x00, 1 | 1u << 4); bp(0x28, 0 | 0 << 3 | 1 << 6); bp(0xC0, 0x08FFF8); bp(0xC1, 0x08FFC0);
    bp(0x20, 342 << 12 | 342); bp(0x21, (342 + 639) << 12 | (342 + 455)); bp(0x59, 342 >> 1 << 10 | 342 >> 1);
    bp(0x43, 0); bp(0x40, 0x17); bp(0x41, 0x18); bp(0x4F, 0); bp(0x50, 0); bp(0x51, 0xFFFFFF);
    flush();
}
static const unsigned fbytes[4] = {1, 1, 2, 4};
static float value(const Got* g, int i, unsigned v, unsigned c)
{
    const WiiGxXfInput* in = &g->x.in[i];
    const uint8_t* p = g->data + in->off + (size_t)v * in->stride + c * fbytes[in->fmt];
    float f; int16_t s;
    switch (in->fmt) { case WII_GX_XF_BYTE: return (int8_t)*p; case WII_GX_XF_UBYTE: return *p; case WII_GX_XF_SHORT: memcpy(&s, p, 2); return s; }
    memcpy(&f, p, 4); return f;
}
/* one component of a GX attribute in format f (0 u8, 1 s8, 2 u16, 3 s16, 4 float) */
static void comp(unsigned f) { if (f < 2) w8(rnd()); else if (f < 4) w16(rnd()); else wf((float)((int)(rnd() % 20001) - 10000) / 64.0f); }
int main(void)
{
    unsigned draws = 0, twins = 0, indexed = 0, several = 0;
    for (uint32_t i = 0; i < RAM; i++) ram[i] = (uint8_t)rnd();
    for (int round = 0; round < 3000; round++) {
        /* one description, one stream, both ways */
        const unsigned pf = rnd() % 5, pc = 1, nf = rnd() % 3 == 0 ? 4 : rnd() % 2 ? 3 : 1, tf = rnd() % 5, src0 = rnd() % 3, src1 = rnd() % 3, two = rnd() % 4 != 0, nrm = src0 == 1 || (two && src1 == 1) || rnd() % 4 == 0;
        const unsigned pidx = rnd() % 3 == 0, tidx = rnd() % 3 == 0, col = rnd() % 4 != 0, nv = 3 * (1 + rnd() % 20), frac = rnd() % 12;
        const uint32_t keep = seed;
        for (int way = 0; way < 2; way++) {
            seed = keep; to = &got[way]; to->n = to->plain = 0; mem_at = 0;
            wii_gx_opt_together = way;
            WiiGxBackend be; memset(&be, 0, sizeof be);
            be.frame_begin = be_begin; be.draw = be_draw; be.copy = be_copy; be.tex_alloc = be_talloc; be.tex_free = be_tfree; be.tex_upload = be_upload; be.xf_alloc = be_xalloc; be.xf_draw = be_xdraw;
            wii_gx_init(&be, ram_fn, 8u << 20); setup();
            cp(0x50, (pidx ? 3u : 1u) << 9 | (nrm ? 1u : 0u) << 11 | (col ? 1u : 0u) << 13); cp(0x60, tidx ? 3u : 1u);
            cp(0x70, pc | pf << 1 | frac << 4 | nf << 10 | 1u << 13 | 5u << 14 | 1u << 21 | tf << 22 | frac << 25 | 1u << 30);
            cp(0xA0, 0x200000); cp(0xB0, 12); cp(0xA4, 0x300000); cp(0xB4, 8);
            static const uint32_t gen[3] = {5u << 7, 1u << 2 | 1u << 7, 1u << 2};       /* texcoord 0, normal, position */
            const unsigned ng = two ? 2 : 1;
            xf1(0x103F, ng); xf1(0x1040, gen[src0]); xf1(0x1041, gen[src1]);
            static const float dual[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            xf(64 * 4 + 0x500 - 64 * 4, dual, 12);
            bp(0x00, ng | 1u << 4 | (ng - 1) << 10); bp(0x28, 0 | 0 << 3 | 1 << 6 | (1u | 1u << 3 | 1u << 6) << 12);
            bp(0xC2, 0x08F0F8 & 0xFFFFF0); bp(0xC3, 0x08FFC0);
            for (unsigned t = 0; t < 2; t++) { bp(0x80 + t, 1u << 7 | 1u << 4); bp(0x88 + t, 7 | 7 << 10 | 5 << 20); bp(0x94 + t, (SHEET + t * 0x1000) >> 5); }
            w8(0x90); w16(nv);
            for (unsigned v = 0; v < nv; v++) {
                if (pidx) w16(rnd() % 1000); else for (int k = 0; k < 3; k++) comp(pf);
                if (nrm) for (int k = 0; k < 3; k++) comp(nf);
                if (col) w32(rnd() << 8 | (rnd() & 255));
                if (tidx) w16(rnd() % 1000); else for (int k = 0; k < 2; k++) comp(tf);
            }
            bp(0x49, 0); bp(0x4A, 639 | 455 << 10); bp(0x52, 1u << 14 | 1u << 11); flush();
        }
        const Got *a = &got[0], *b = &got[1];
        CHECK(a->n == b->n && a->plain == b->plain, "round %d: %d / %d draws, %d / %d not by the GPU", round, a->n, b->n, a->plain, b->plain);
        if (a->n != 1 || b->n != 1) continue;
        draws++; indexed += pidx || tidx;
        CHECK(a->nv == b->nv && a->ni == b->ni && !memcmp(a->idx, b->idx, a->ni * 2), "round %d: the indices differ", round);
        unsigned rec = 0, arrays = 0;
        for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
            const WiiGxXfInput *p = &a->x.in[i], *q = &b->x.in[i];
            CHECK(p->cnt == q->cnt && p->fmt == q->fmt && p->size == q->size && p->twin == q->twin && !memcmp(p->fixed, q->fixed, sizeof p->fixed), "round %d input %d: described in another way", round, i);
            if (!p->cnt) continue;
            arrays++;
            CHECK(p->stride == p->size && !(q->size & 3u) && q->size >= q->cnt * fbytes[q->fmt], "round %d input %d: size %u", round, i, q->size);
            CHECK(q->off == rec, "round %d input %d: at %u, not %u", round, i, q->off, rec);
            rec += q->size;
            int same = 1;
            for (unsigned v = 0; v < a->nv && same; v++) for (unsigned c = 0; c < p->cnt; c++) { const float x = value(a, i, v, c), y = value(b, i, v, c); if (memcmp(&x, &y, 4)) { same = 0; CHECK(0, "round %d input %d vertex %u component %u: %g, not %g", round, i, v, c, (double)y, (double)x); break; } }
            CHECK(same, "round %d input %d", round, i);
            if (q->twin) { twins++; const WiiGxXfInput* o = &b->x.in[q->twin - 1];
                CHECK(q->twin - 1 < i && o->cnt == q->cnt && o->fmt == q->fmt && a->x.in[q->twin - 1].off == p->off, "round %d: twin of %d", round, q->twin - 1);
                for (unsigned v = 0; v < b->nv; v++) for (unsigned c = 0; c < q->cnt; c++) { const float m = value(b, i, v, c), n = value(b, q->twin - 1, v, c); CHECK(!memcmp(&m, &n, 4), "round %d: the twin differs", round); } }      /* (NaNs too) */
        }
        for (int i = 0; i < WII_GX_XF_INPUTS; i++) if (b->x.in[i].cnt) CHECK(b->x.in[i].stride == rec, "round %d input %d: %u bytes a vertex, not %u", round, i, b->x.in[i].stride, rec);
        several += arrays > 2;
    }
    wii_gx_shutdown();
    CHECK(draws > 1500 && twins > 50 && indexed > 500 && several > 500, "the rounds did not reach it: %u draws, %u twins, %u indexed, %u with three inputs or more", draws, twins, indexed, several);
    printf("the values of a vertex together: %u draws (%u indexed, %u inputs twice), %d checks, %d failed\n", draws, indexed, twins, checks, failed);
    return failed != 0;
}
