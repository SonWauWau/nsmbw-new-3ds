/* test_wii_gx_redo.c - a frame the backend left out, but in which the game takes a picture of the screen it takes only once
 * (wii_gx.c wii_gx_opt_redo): it must be drawn after all, exactly as if it had never been left out.
 * Random streams (matrices, TEV / blend / depth registers, masked writes, palettes, direct draws, display lists with draws and
 * even copies in them, copies that come every frame and copies that come once, textures from both), cut into random pieces, run
 * once with every frame drawn and once with a backend that refuses frames at random. For every frame the second run draws, all
 * that reached the backend (states, vertices, texels, copies and what the copied pictures were made of) must be the same.
 * Both ways of drawing: vertices transformed on the CPU, and the GPU transform with the vertex cache.
 * What it does NOT check: guest RAM that changes between the two runs of a frame (the game's thread goes on meanwhile).
 * gcc -std=gnu11 -I. wii_gx.c test_wii_gx_redo.c -lm */
#include "wii_gx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int fails; static unsigned long checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (fails++ < 12) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
#define RAM 0x1000000u
#define FRAMES 700
#define A_POS 0x10000u          /* 64 positions (3 floats) */
#define A_TEX 0x20000u          /* 8 textures of 32x32 CI8 / RGB565, 4 KB apart */
#define A_PAL 0x40000u          /* 16 palettes of 256 entries, 512 bytes apart */
#define A_DL  0x80000u          /* display lists, one behind the other: none changes while the stream is played */
#define REG_COPIES 3
static uint8_t ram[RAM], pool[1 << 20] __attribute__((aligned(16))), room[1 << 20] __attribute__((aligned(16)));
static uint32_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static uint32_t below(uint32_t n) { return (rnd() >> 8) % n; }

/* ---- the backend: a hash of everything that reaches it, per frame */
static uint64_t h, out[2][FRAMES + 1]; static int pass, frame, refuse_must, asked_must; static uint32_t skip_rs;
static uint8_t again[FRAMES + 1], left[FRAMES + 1];
static uint64_t hashed(uint64_t k, const void* p, size_t n) { const uint8_t* b = p; for (size_t i = 0; i < n; i++) k = (k ^ b[i]) * 0x100000001B3ull; return k; }
static void mix(const void* p, size_t n) { h = hashed(h, p, n); }
typedef struct { unsigned w, h, f; uint8_t* d; uint64_t id; } Tex;
static int be_begin(void* u)
{
    (void)u;
    if (pass) {
        skip_rs = skip_rs * 1103515245u + 12345u;
        if (wii_gx_must_draw) { asked_must++; if (refuse_must) return 0; again[frame] = 1; left[frame] = 0; }
        else if (skip_rs >> 16 & 1) { left[frame] = 1; return 0; }
    }
    h = 0xCBF29CE484222325ull;
    return 1;
}
/* The state goes into the hash with every corner of every triangle: where the stream is cut, one run of draws arrives in two calls */
static uint64_t state_hash(const WiiPicaState* s)
{
    uint64_t k = 0xCBF29CE484222325ull;
    WiiPicaState c = *s;                         /* the pointers in it are not the same in two runs: what they point to is */
    for (int i = 0; i < 3; i++) {
        const WiiGxTex* t = s->tex[i].tex; c.tex[i].tex = NULL;
        if (i >= s->ntex || !t) continue;
        const Tex* x = t->handle;
        k = hashed(hashed(k, &t->iw, sizeof t->iw), &t->ih, sizeof t->ih);
        k = t->data ? hashed(k, t->data, wii_gx_pica_bytes(t->fmt, t->w, t->h)) : hashed(k, &x->id, 8);
    }
    return hashed(k, &c, sizeof c);
}
static void be_draw(void* u, const WiiPicaState* s, const WiiPicaVtx* v, unsigned nv, const uint16_t* i, unsigned ni) 
{
    (void)u; const uint64_t k = state_hash(s);
    for (unsigned a = 0; a < ni; a++) { CHECK(i[a] < nv, "index %u of %u", i[a], nv); mix(&k, 8); mix(&v[i[a]], sizeof *v); }
}
static uint8_t* be_alloc(void* u, unsigned bytes, unsigned nidx, uint16_t** idx) { (void)u; if (bytes + 2 * nidx > sizeof room) return NULL; *idx = (uint16_t*)(void*)(room + bytes); return room; }
static void be_xf(void* u, const WiiPicaState* s, const WiiGxXf* x, const uint8_t* d, unsigned nv, const uint16_t* idx, unsigned ni)
{
    static const uint8_t fs[4] = {1, 1, 2, 4};
    (void)u; (void)nv;
    const uint64_t t = hashed(hashed(hashed(state_hash(s), x->xfm, 4 * 4 * 3), x->us, sizeof x->us), x->pscale, 16);
    for (unsigned k = 0; k < ni; k++) {
        mix(&t, 8);
        for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
            const WiiGxXfInput* in = &x->in[i];
            if (in->cnt) mix(d + in->off + (size_t)idx[k] * in->stride, (size_t)fs[in->fmt] * in->cnt); else mix(in->fixed, 16);
        }
    }
}
static unsigned long lost_copies;
static void be_copy(void* u, const WiiGxCopy* c, int drawn)
{
    (void)u;
    if (!c->to_xfb) {
        Tex* t = c->tex ? c->tex->handle : NULL;
        if (!t) return;
        c->tex->data = NULL;                     /* as gx_citro.c: the picture is on the GPU only */
        if (drawn) { mix(&c->dest, 4); mix(&c->w, 4); mix(&c->half, 4); t->id = h; } else lost_copies++;
        return;
    }
    if (drawn) { mix(&c->clear_rgba, 4); out[pass][frame] = h; } else out[pass][frame] = 0;
    frame++;
}
static void* be_talloc(void* u, unsigned w, unsigned hh, unsigned f, uint8_t** d) { (void)u; Tex* t = calloc(1, sizeof *t); t->w = w; t->h = hh; t->f = f; *d = t->d = calloc(1, wii_gx_pica_bytes(f, w, hh)); return t; }
static void be_tfree(void* u, void* p) { (void)u; if (p) { free(((Tex*)p)->d); free(p); } }
static uint8_t* be_pool(void* u, size_t* n) { (void)u; *n = sizeof pool; return pool; }
static const uint8_t* ram_fn(uint32_t a, uint32_t n) { a &= 0x3FFFFFFF; return a < RAM && n <= RAM - a ? ram + a : NULL; }

/* ---- the stream */
static uint8_t *S, *D; static size_t sn, cap;    /* D: where w8 writes instead (a display list in RAM) */
static size_t dn;
static void w8(uint32_t v) { if (D) { D[dn++] = (uint8_t)v; return; } if (sn == cap) S = realloc(S, cap = cap ? 2 * cap : 1 << 16); S[sn++] = (uint8_t)v; }
static void w16(uint32_t v) { w8(v >> 8); w8(v); }
static void w32(uint32_t v) { w16(v >> 16); w16(v); }
static void wf(float f) { uint32_t u; memcpy(&u, &f, 4); w32(u); }
static void bp(unsigned r, uint32_t v) { w8(0x61); w32(r << 24 | (v & 0xFFFFFF)); }
static void cp(unsigned r, uint32_t v) { w8(8); w8(r); w32(v); }
static void xf(unsigned a, const float* f, unsigned n) { w8(0x10); w32((n - 1) << 16 | a); for (unsigned i = 0; i < n; i++) wf(f[i]); }
static void xf1(unsigned a, uint32_t v) { w8(0x10); w32(a); w32(v); }
static float small(void) { return (float)(int)(below(2000)) / 1000.0f - 1.0f; }
static void put32(uint32_t a, uint32_t v) { for (int i = 0; i < 4; i++) ram[a + (unsigned)i] = (uint8_t)(v >> (24 - 8 * i)); }

static uint32_t one_addr[FRAMES * 4]; static int n_one, one_frame[FRAMES * 4], want_again[FRAMES + 1];
static int fr, reg_done; static uint32_t dl_next;
static void texture(uint32_t addr, unsigned w, unsigned hh, unsigned fmt)       /* unit 0 */
{
    bp(0x80, 0); bp(0x88, (w - 1) | (hh - 1) << 10 | fmt << 20); bp(0x94, addr >> 5);
}
static int any;                                  /* this frame has drawn: before that there is nothing to copy */
static void draw_direct(void);
static void copy(uint32_t addr, int half) { if (!any) draw_direct();
    bp(0x49, 0); bp(0x4A, (64 - 1) | (64 - 1) << 10); bp(0x4B, addr >> 5); bp(0x52, 1u << 11 | (uint32_t)half << 9 | 6u << 4); }
static void draw_direct(void)
{
    const unsigned n = 1 + below(4); w8(0x80); w16(4 * n); any = 1;
    for (unsigned i = 0; i < 4 * n; i++) { wf(small()); wf(small()); wf(small()); w32(rnd()); wf(small()); wf(small()); }
}
static void op(int depth);
static void one_shot(void)
{
    /* a new address, or one that was used long ago */
    uint32_t a = n_one > 40 && below(3) == 0 ? one_addr[(unsigned)n_one - 40 + below(4)] : 0;
    for (int i = 0; i < n_one; i++) if (one_addr[i] == a && fr - one_frame[i] <= 4) a = 0;
    if (!a) a = 0x01000000u + 0x4000u * (uint32_t)n_one;
    one_addr[n_one] = a; one_frame[n_one++] = fr;
    want_again[fr] = 1;
    copy(a, (int)below(2));
}
static void op(int depth)
{
    float m[12];
    switch (below(depth ? 9 : 12)) {
    case 0: for (int i = 0; i < 12; i++) m[i] = small(); xf(0, m, 12); break;                         /* the position matrix */
    case 1: bp(0xE0 + 2 * below(4), below(0x7FF) | below(0x7FF) << 12); bp(0xE1 + 2 * below(4), below(0x7FF) | below(0x7FF) << 12); break;
    case 2: bp(0xE0 + below(8), 0x800000u | (rnd() & 0xFF0FF)); break;                                /* konst colours */
    case 3: bp(0x41, below(2) | below(2) << 3 | 1 << 4 | below(6) << 5 | below(6) << 8); bp(0x40, 1 | below(8) << 1 | below(2) << 4); break;
    case 4: bp(0xFE, rnd() & 0xFFF); bp(0x41, rnd() & 0x71B); break;                                  /* masked */
    case 5: { const unsigned t = below(5); bp(0x64, (A_PAL + 512 * below(16)) >> 5); bp(0x65, t | 16 << 10); bp(0x98, t | 1 << 10); } break;
    case 6: if (below(3)) texture(A_TEX + 0x1000 * below(8), 32, 32, below(2) ? 9 : 4);
            else if (reg_done && below(2)) texture(0x00F00000u + 0x10000u * below((uint32_t)reg_done), 64, 64, 6);
            else if (n_one) texture(one_addr[(unsigned)(n_one > 12 ? n_one - 12 : 0) + below(n_one > 12 ? 12 : (uint32_t)n_one)], 64, 64, 6);
            break;
    case 7: case 8: draw_direct(); break;
    case 9: draw_direct(); break;
    default: {                                                                                        /* a display list */
        const uint32_t a = dl_next;
        if (a > RAM - 0x4000) { draw_direct(); break; }
        D = ram + a; dn = 0;
        const unsigned k = 1 + below(5);
        for (unsigned i = 0; i < k && dn < 1200; i++) op(1);
        if (below(24) == 0 && dn < 1700) one_shot();
        if (dn < 1500) op(1);
        while (dn & 31) w8(0);
        const uint32_t len = (uint32_t)dn; D = NULL;
        w8(0x40); w32(a); w32(len);
        dl_next += len;
    }
    }
}
static void make(uint32_t seed)
{
    rs = seed; sn = 0; n_one = 0; dl_next = A_DL; memset(want_again, 0, sizeof want_again);
    want_again[0] = 1;                           /* the first of the copies that come every frame */
    for (uint32_t i = 0; i < 0x10000; i += 4) put32(A_TEX + i, rnd());
    for (uint32_t i = 0; i < 16 * 512; i += 4) put32(A_PAL + i, rnd());
    /* one vertex format: position 3 floats, colour RGBA8, texcoord 2 floats, all direct */
    cp(0x50, 1u << 9 | 1u << 13); cp(0x60, 1); cp(0x70, 1u | 4u << 1 | 1u << 13 | 5u << 14 | 1u << 21 | 4u << 22); cp(0x80, 0x80000000u); cp(0x90, 0);
    const float id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, vp[6] = {320, -228, 16777215, 662, 570, 16777215}, pr[6] = {1, 0, 1, 0, -1, 0};
    xf(0, id, 12); xf(0x101A, vp, 6); xf(0x1020, pr, 6); xf1(0x1026, 1); xf1(0x1009, 1); xf1(0x103F, 1); xf1(0x1040, 0x5u << 7); xf1(0x1018, 0x3Cu << 6 | 0x3C); xf1(0x1050, 0x3D);
    xf(0xF0, id, 12);
    bp(0x00, 1 | 1 << 4); bp(0x28, 0 | 0 << 3 | 1 << 6 | 0 << 7); bp(0xC0, 0x08F0F8 & 0xFFFFFF); bp(0xC1, 0x08FFA0); bp(0xF6, 0x4); bp(0xF7, 0xE);
    bp(0x20, 342 << 12 | 342); bp(0x21, (342 + 639) << 12 | (342 + 455)); bp(0x59, 342 >> 1 << 10 | 342 >> 1);
    bp(0x43, 0); bp(0x40, 0x17); bp(0x41, 0x18); bp(0x4F, 0); bp(0x50, 0); bp(0x51, 0xFFFFFF);
    texture(A_TEX, 32, 32, 4);
    for (fr = 0; fr < FRAMES; fr++) {
        reg_done = any = 0;
        texture(A_TEX + 0x1000 * below(8), 32, 32, 4);     /* not the last frame's regular copy: one frame old if that was left out, as it should be */
        const unsigned n = 6 + below(24), third = n / (REG_COPIES + 1) + 1, one = below(5) == 0 ? below(n) : 99;
        for (unsigned i = 0; i < n; i++) {
            op(0);
            if (i % third == third - 1 && reg_done < REG_COPIES) { copy(0x00F00000u + 0x10000u * (uint32_t)reg_done, reg_done == 1); reg_done++; }
            if (i == one) { draw_direct(); one_shot(); if (below(2)) { draw_direct(); one_shot(); } }
        }
        if (below(4) == 0) draw_direct();
        bp(0x4F, rnd() & 0xFFFF); bp(0x50, rnd() & 0xFFFF);
        bp(0x49, 0); bp(0x4A, 639 | 455 << 10); bp(0x52, 1u << 14 | 1u << 11);
    }
}
static int xfmode;
static void play(int ps, uint32_t cuts)          /* the stream in random pieces */
{
    WiiGxBackend be; memset(&be, 0, sizeof be);
    be.frame_begin = be_begin; be.draw = be_draw; be.copy = be_copy; be.tex_alloc = be_talloc; be.tex_free = be_tfree;
    if (xfmode) { be.xf_alloc = be_alloc; be.xf_draw = be_xf; be.vc_pool = be_pool; }
    pass = ps; frame = 0; h = 0; lost_copies = 0; asked_must = 0; memset(out[ps], 0, sizeof out[ps]); memset(again, 0, sizeof again); memset(left, 0, sizeof left);
    wii_gx_init(&be, ram_fn, 16u << 20);
    uint32_t c = cuts;
    for (size_t o = 0; o < sn;) {
        c = c * 1103515245u + 12345u;
        size_t k = (c >> 16) % ((c >> 8 & 7) == 0 ? 20000 : 700) + 1;
        if (k > sn - o) k = sn - o;
        uint8_t* p = malloc(k); memcpy(p, S + o, k);       /* gone afterwards, as in the ring of wii_gxthread.c */
        wii_gx_run(p, k); memset(p, 0xEE, k); free(p); o += k;
    }
}

int main(void)
{
    unsigned long drawn = 0, skipped = 0, redone = 0, one = 0, blind = 0;
    wii_gx_opt_skip = 0;                         /* every call is compared here; skipping leaves calls out, not pixels: test_gx_skip.sh (with left-out frames too) */
    for (uint32_t seed = 1; seed <= 6; seed++) {
        xfmode = (int)(seed & 1);
        make(seed * 7919u);
        play(0, seed);
        CHECK(frame == FRAMES && !wii_gx_stats()->bad_opcode && !wii_gx_stats()->dl_unparsed, "stream: %d frames, %u bad, %llu lists", frame, wii_gx_stats()->bad_opcode, (unsigned long long)wii_gx_stats()->dl_unparsed);
        CHECK(!lost_copies && !wii_gx_stats()->redone, "nothing is left out in the first run");
        if (xfmode) CHECK(wii_gx_stats()->xf_draws > 1000, "the GPU transform was not used");
        for (int mode = 0; mode < 3; mode++) {   /* as it is / switched off / the GPU never gets ready */
            wii_gx_opt_redo = mode != 1; refuse_must = mode == 2; skip_rs = seed * 31 + 7;
            play(1, seed + 100);
            CHECK(frame == FRAMES, "%d frames", frame);
            unsigned long bad = 0;
            for (int f = 0; f < FRAMES; f++) {
                if (mode == 0) {
                    CHECK(again[f] ? want_again[f] : !(want_again[f] && left[f]), "seed %u frame %d: drawn after all %d, takes a picture once %d, left out %d", seed, f, again[f], want_again[f], left[f]);
                    if (out[1][f]) { drawn++; CHECK(out[1][f] == out[0][f], "seed %u frame %d (%s) is not what it is without leaving frames out", seed, f, again[f] ? "drawn after all" : "drawn at once"); }
                    else { skipped++; CHECK(left[f], "frame %d", f); }
                    redone += again[f]; one += want_again[f];
                } else if (out[1][f] && out[1][f] != out[0][f]) bad++;
            }
            if (mode == 0) CHECK((int)wii_gx_stats()->redone == asked_must && !wii_gx_stats()->redo_failed, "stats: %llu redone, %d asked, %llu failed", (unsigned long long)wii_gx_stats()->redone, asked_must, (unsigned long long)wii_gx_stats()->redo_failed);
            else { CHECK(bad > 5, "mode %d: the lost pictures are not seen by this test", mode); blind += bad; }
            CHECK(mode == 0 ? !wii_gx_stats()->copies_lost : wii_gx_stats()->copies_lost > 5, "mode %d: %llu pictures counted as lost", mode, (unsigned long long)wii_gx_stats()->copies_lost);
            if (mode == 2) CHECK(wii_gx_stats()->redone == 0 && wii_gx_stats()->redo_failed > 10, "refused: %llu, %llu", (unsigned long long)wii_gx_stats()->redone, (unsigned long long)wii_gx_stats()->redo_failed);
        }
        wii_gx_opt_redo = 1; refuse_must = 0;
    }
    wii_gx_shutdown();
    printf("left-out frames with a picture taken once: %lu checks, %d failed; %lu frames drawn, %lu left out, %lu drawn after all (%lu take one); "
           "without that %lu frames would show a wrong picture\n", checks, fails, drawn, skipped, redone, one, blind);
    free(S);
    return fails != 0;
}
