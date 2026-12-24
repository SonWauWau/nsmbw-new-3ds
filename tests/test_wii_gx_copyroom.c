/* test_wii_gx_copyroom.c - the textures of EFB copies: asked for with copy_alloc (no memory of the CPU), and old ones go back when there is
 * no room (wii_gx_copy_no_room). A backend with room for ROOM pictures. gcc test_wii_gx_copyroom.c wii_gx.c -lm */
#include "wii_gx.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int checks, failed;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (failed++ < 12) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
#define RAM 0x1000000u
#define SHEET 0x100000u
#define ROOM 10
static uint8_t ram[RAM];
typedef struct { int stored, shows; } H;
static int stored, live, refused, linear, picture, made, sizes;
static const WiiPicaState* seen; static WiiPicaState seen_st;
static int be_begin(void* u) { (void)u; return 1; }
static void be_draw(void* u, const WiiPicaState* st, const WiiPicaVtx* v, unsigned nv, const uint16_t* i, unsigned ni) { (void)u; (void)v; (void)nv; (void)i; (void)ni; seen_st = *st; seen = &seen_st; }
static void* be_talloc(void* u, unsigned w, unsigned h, unsigned f, uint8_t** d) { (void)u; if (w == 32 && h == 32) linear++; live++; H* t = calloc(1, sizeof *t + wii_gx_pica_bytes(f, w, h)); *d = (uint8_t*)(t + 1); return t; }
static void* be_calloc(void* u, unsigned w, unsigned h) { (void)u; CHECK(sizes || (w == 32 && h == 32), "%u x %u", w, h); live++; made++; return calloc(1, sizeof(H)); }
static void be_tfree(void* u, void* p) { (void)u; if (!p) return; H* t = p; stored -= t->stored; live--; free(t); }
static void be_upload(void* u, void* p) { (void)u; (void)p; }
static void be_copy(void* u, const WiiGxCopy* c, int drawn)
{
    (void)u; (void)drawn;
    if (c->to_xfb || !c->tex) return;
    H* t = c->tex->handle;
    CHECK(t != NULL, "a copy without a handle");
    if (!t) return;
    c->tex->lost = 1;
    if (!t->stored) { if (stored == ROOM) { refused++; wii_gx_copy_no_room = 1; return; } t->stored = 1; stored++; }
    t->shows = picture; c->tex->lost = 0;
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
static float shift;              /* another position: another drawing (the same one again is not copied) */
static void draw(uint32_t sheet)
{
    bp(0x66, 0); bp(0x80, 1 << 4 | 1 << 7 | 5u << 5); bp(0x88, 1023 | 1023 << 10 | 5 << 20); bp(0x94, sheet >> 5);
    w8(0x80); w16(4);
    for (int i = 0; i < 4; i++) { const float x = i == 1 || i == 2, y = i > 1; wf(x - 0.5f + shift); wf(y - 0.5f); wf(-0.5f); w32(0xFFFFFFFF); wf(x); wf(y); }
    flush();
}
static void xfb(void) { bp(0x49, 0); bp(0x4A, 639 | 455 << 10); bp(0x52, 1u << 14 | 1u << 11); flush(); }
static void coin_copy(uint32_t to) { bp(0x49, 0); bp(0x4A, 31 | 31 << 10); bp(0x4B, to >> 5); bp(0x52, 6u << 4); flush(); }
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
static const WiiGxTex* tex0(uint32_t sheet) { seen = NULL; draw(sheet); return seen && seen->ntex ? seen->tex[0].tex : NULL; }

#define AT(i) (0x800000u + 0x1000u * (uint32_t)(i))
static void frame(const int* copies, int n) { for (int i = 0; i < n; i++) { shift = (float)(++picture & 1023) / 4096.0f; draw(SHEET); shift = 0; coin_copy(AT(copies[i])); } xfb(); }
int main(void)
{
    for (int with = 0; with < 2; with++) {
        WiiGxBackend be; memset(&be, 0, sizeof be);
        be.frame_begin = be_begin; be.draw = be_draw; be.copy = be_copy; be.tex_alloc = be_talloc; be.tex_free = be_tfree; be.tex_upload = be_upload;
        if (with) be.copy_alloc = be_calloc;
        stored = refused = linear = live = picture = 0;
        wii_gx_init(&be, ram_fn, 32u << 20); setup();
        const WiiGxStats* s = wii_gx_stats();
        /* a level: 8 pictures, each made once a frame; one more (30) that is only drawn with after its first frame */
        static const int first[] = {0, 1, 2, 3, 4, 5, 6, 7, 30}, on[] = {0, 1, 2, 3, 4, 5, 6, 7};
        frame(first, 9);
        for (int f = 0; f < 100; f++) { tex0(AT(30)); frame(on, 8); }
        CHECK(stored == 9 && !refused && !s->copies_dropped, "one level: %d stored, %d refused, %llu given back", stored, refused, (unsigned long long)s->copies_dropped);
        CHECK(with ? linear == 0 : linear == 9, "%d times memory of the CPU", linear);
        /* the next one has 5 others: no room for 4 of them until the first level's are old enough */
        static const int next[] = {10, 11, 12, 13, 14};
        int full = -1;
        for (int f = 0; f < 100; f++) {
            const int was = refused; const uint64_t gone = s->copies_dropped;
            tex0(AT(30)); frame(next, 5);
            CHECK(s->copies_dropped - gone <= 1, "more than one a picture");
            if (f + 1 < (int)WII_GX_COPY_STALE) CHECK(s->copies_dropped == 0, "frame %d: a picture used %d frames ago went", f, f);
            if (refused == was && full < 0) full = f;
        }
        CHECK(full > 0 && full <= (int)WII_GX_COPY_STALE + 8, "all pictures there from frame %d on", full);
        CHECK(s->copies_dropped >= 4 && s->copies_dropped <= 5 && stored <= ROOM, "%llu given back, %d stored", (unsigned long long)s->copies_dropped, stored);
        const WiiGxTex* t = tex0(AT(30));
        CHECK(t && t->handle && ((H*)t->handle)->stored && ((H*)t->handle)->shows == 9, "the picture that is still drawn with was given back");
        /* nothing is old enough: nothing goes, whatever is missing */
        const uint64_t gone = s->copies_dropped;
        static const int many[] = {10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21};
        for (int f = 0; f < 200; f++) frame(many, 12);
        const uint64_t after = s->copies_dropped;
        for (int f = 0; f < 200; f++) frame(many, 12);
        CHECK(after >= gone && s->copies_dropped == after && stored == ROOM, "pictures in use were given back: %llu", (unsigned long long)(s->copies_dropped - after));
        /* the first level again: one that was given back is made anew */
        for (int f = 0; f < 100; f++) frame(on, 8);
        const int was = refused; frame(on, 8);
        CHECK(refused == was && stored <= ROOM, "back in the first level: %d refused", refused - was);
        wii_gx_shutdown();
        CHECK(stored == 0 && live == 0, "%d textures left", live);
    }
    {   /* the oldest goes first */
        WiiGxBackend be; memset(&be, 0, sizeof be);
        be.frame_begin = be_begin; be.draw = be_draw; be.copy = be_copy; be.tex_alloc = be_talloc; be.tex_free = be_tfree; be.tex_upload = be_upload; be.copy_alloc = be_calloc;
        stored = refused = linear = live = picture = 0;
        wii_gx_init(&be, ram_fn, 32u << 20); setup();
        static const int a0[] = {51}, a1[] = {50}, a2[] = {52}, on[] = {0, 1, 2, 3, 4, 5, 6}, more[] = {0, 1, 2, 3, 4, 5, 6, 60};
        frame(a0, 1); for (int f = 0; f < 5; f++) frame(on, 7);
        frame(a1, 1); for (int f = 0; f < 5; f++) frame(on, 7);
        frame(a2, 1); for (int f = 0; f < 70; f++) frame(on, 7);
        CHECK(stored == ROOM && !refused, "%d stored", stored);
        for (int f = 0; f < 9 && !wii_gx_stats()->copies_dropped; f++) frame(more, 8);
        const WiiGxTex *t = tex0(AT(51)); const int gone = !t || !t->handle || !((H*)t->handle)->shows; t = tex0(AT(50)); const int there = t && t->handle && ((H*)t->handle)->stored; t = tex0(AT(52));
        CHECK(wii_gx_stats()->copies_dropped == 1 && gone && there && t && t->handle && ((H*)t->handle)->stored, "not the oldest one went");
        wii_gx_shutdown();
    }
    for (int two = 1; two >= 0; two--) {     /* one address, copies of two sizes in every frame (World 2's heat haze): the textures stay */
        WiiGxBackend be; memset(&be, 0, sizeof be);
        be.frame_begin = be_begin; be.draw = be_draw; be.copy = be_copy; be.tex_alloc = be_talloc; be.tex_free = be_tfree; be.tex_upload = be_upload; be.copy_alloc = be_calloc;
        stored = refused = linear = live = picture = made = 0; sizes = 1; wii_gx_opt_copy_two = two;
        wii_gx_init(&be, ram_fn, 32u << 20); setup();
        const uint32_t A = AT(3);
        draw(SHEET); xfb();
        const int base = live;                 /* the sheet, and one of white */
        int at2 = 0;
        for (int f = 0; f < 20; f++) {
            for (int k = 0; k < 2; k++) {
                const unsigned w = k ? 64 : 128, h = k ? 128 : 64;
                shift = (float)(++picture & 1023) / 4096.0f; draw(SHEET); shift = 0;
                bp(0x49, 0); bp(0x4A, (w - 1) | (h - 1) << 10); bp(0x4B, A >> 5); bp(0x52, 6u << 4); flush();
                const WiiGxTex* t = tex0(A);
                CHECK(t && t->handle && t->w == w && t->h == h && t->iw == w && t->ih == h, "frame %d: the texture of copy %d is %u x %u", f, k, t ? t->w : 0, t ? t->h : 0);
                CHECK(t && t->handle && ((H*)t->handle)->shows == picture, "frame %d: copy %d shows picture %d, not %d", f, k, t && t->handle ? ((H*)t->handle)->shows : -1, picture);
            }
            xfb();
            if (f == 1) at2 = made;
        }
        CHECK(two ? made == 2 && at2 == 2 && live - base == 2 : made == 40, "%d textures made, %d live", made, live);
        CHECK(wii_gx_stats()->efb_tex_bytes == (two ? 2u : 1u) * 128 * 64 * 4, "%llu bytes counted", (unsigned long long)wii_gx_stats()->efb_tex_bytes);
        if (two) {
            CHECK(wii_gx_stats()->copies_other == 38, "%llu copies into the second one", (unsigned long long)wii_gx_stats()->copies_other);
            /* one of the sizes does not come any more: its texture goes back when there is no room */
            for (int f = 0; f < 70; f++) { shift = (float)(++picture & 1023) / 4096.0f; draw(SHEET); shift = 0; bp(0x49, 0); bp(0x4A, 127 | 63 << 10); bp(0x4B, A >> 5); bp(0x52, 6u << 4); flush(); tex0(A); xfb(); }
            const int l = live; wii_gx_copy_no_room = 1; draw(SHEET); xfb();
            CHECK(live == l - 1 && wii_gx_stats()->copies_dropped == 1 && wii_gx_stats()->efb_tex_bytes == 128 * 64 * 4, "the second texture stays: %d live, %llu given back", live, (unsigned long long)wii_gx_stats()->copies_dropped);
            const WiiGxTex* t = tex0(A);
            CHECK(t && t->handle && ((H*)t->handle)->shows == picture, "the one in use went");
            /* a third size: never more than two */
            for (int f = 0; f < 9; f++) { const unsigned w = 32u << f % 3; shift = (float)(++picture & 1023) / 4096.0f; draw(SHEET); shift = 0; bp(0x49, 0); bp(0x4A, (w - 1) | 63 << 10); bp(0x4B, A >> 5); bp(0x52, 6u << 4); flush(); t = tex0(A); CHECK(t && t->w == w && ((H*)t->handle)->shows == picture, "three sizes"); xfb(); CHECK(live - base <= 2, "%d textures for one address", live - base); }
            /* another 64 addresses push it out: both go */
            for (int i = 0; i < 70; i++) { shift = (float)(++picture & 1023) / 4096.0f; draw(SHEET); shift = 0; coin_copy(AT(100 + i)); xfb(); }
            CHECK(live - base == 64, "%d textures live", live - base);
        }
        wii_gx_shutdown();
        CHECK(stored == 0 && live == 0, "%d textures left", live);
        wii_gx_opt_copy_two = 1; sizes = 0;
    }
    printf("textures of EFB copies, no room for them: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
