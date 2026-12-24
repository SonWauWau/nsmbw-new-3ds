/* test_wii_gx_cache.c - wii_gx.c's vertex cache and report-driven texture checks (wii_gx_touch).
 * A small synthetic scene (16 display lists with indexed positions + texcoords, 6 textures) whose RAM changes at random:
 * every change is reported, as the launcher does for DCFlushRange & co. What reaches the backend per frame (vertices resolved
 * through the indices, matrices, texels) must be the same as without any cache. Then the opposite: a change that is NOT
 * reported must be seen by the check mode, and without it be repaired (and counted) by the periodic comparison.
 * gcc -std=c11 -I. wii_gx.c test_wii_gx_cache.c -lm */
#include "wii_gx.h"
#include "wii_xf_chunk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (fails++ < 20) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } } while (0)
#define RAM 0x100000u
#define LISTS 16
#define TEXS 6
#define A_POS 0x10000u          /* arrays: 256 x 3 floats per list, 4 KB apart; texcoords behind */
#define A_TC  0x30000u
#define A_DL  0x50000u          /* display lists, 1 KB apart: four share a page */
#define A_TEX 0x60000u          /* 32x32 RGB565 (2 KB), a page each */
#define FRAMES 900
static uint8_t ram[RAM], pool[3 << 20] __attribute__((aligned(16))), room[1 << 20] __attribute__((aligned(16)));
static size_t pool_size;
#define SEED 0xCBF29CE484222325ull
static uint64_t hash, set_hash; static unsigned ndraw, from_pool, tex_late; static int cur_tex;
static const void *copied, *bound;                /* texture handles: the last EFB copy's, the last draw's */
static uint32_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static uint64_t join(uint64_t a, uint64_t b) { a = (a ^ b) * 0x9E3779B97F4A7C15ull; return a ^ a >> 32; }
static void mix(const void* p, size_t n) { const uint8_t* b = p; for (size_t i = 0; i < n; i++) hash = (hash ^ b[i]) * 0x100000001B3ull; }

static const uint8_t* ram_fn(uint32_t a, uint32_t n) { a &= 0x3FFFFFFF; return a < RAM && n <= RAM - a ? ram + a : NULL; }
static uint8_t* be_alloc(void* u, unsigned bytes, unsigned nidx, uint16_t** idx)
{
    (void)u; if (bytes + 2 * nidx > sizeof room) return NULL;
    *idx = (uint16_t*)(void*)(room + bytes); return room;
}
/* what a GPU that starts before the frame's end sees (gx_citro.c stream_split): the pool in its memory, brought up to date with
 * the parts wii_gx_vc_written names, at random moments between two draws; every draw since the last time must then find its data */
static uint8_t seen[sizeof pool]; static struct { const uint8_t* p; size_t n; } wait_for[4096]; static unsigned n_wait; static unsigned long part_bytes, part_calls, part_draws;
static void parts(int now)
{
    uint32_t r[8][2]; static uint32_t own = 1;       /* not rnd(): the scene must stay the same with and without the cache */
    own = own * 1103515245u + 12345u;
    if (!now && (own >> 16) % 7) return;
    const unsigned k = wii_gx_vc_written(r, 8);
    for (unsigned i = 0; i < k; i++) { memcpy(seen + r[i][0], pool + r[i][0], r[i][1]); part_bytes += r[i][1]; }
    part_calls++;
    for (unsigned i = 0; i < n_wait; i++) CHECK(!memcmp(seen + (wait_for[i].p - pool), wait_for[i].p, wait_for[i].n), "the GPU would read old vertices or indices (%zu bytes at %zu)", wait_for[i].n, (size_t)(wait_for[i].p - pool));
    part_draws += n_wait; n_wait = 0;
}
/* what comes from the pool has its parts (made again here from what the GPU gets) and names equal vertices once */
static unsigned long parts_ok, twins;
static void parts_check(const WiiGxXf* x, const uint8_t* d, unsigned nv, const uint16_t* idx, unsigned ni)
{
    static WiiXfChunk want[4096];
    const unsigned n = wii_xf_chunk_count(ni);
    CHECK(x->has_box && x->nchunk == n, "%u parts of %u", x->nchunk, n);
    if (x->nchunk != n || n > 4096 || !wii_xf_chunks_make(want, &x->in[WII_GX_XF_POS], d, x->box, idx, ni)) return;
    CHECK(!memcmp(want, x->chunk, n * sizeof *want), "the parts are not this run's");
    parts_ok++;
    for (unsigned a = 0; a < ni; a++)
        for (unsigned b = 0; b < a; b++) {
            if (idx[a] == idx[b]) continue;
            int same = 1;
            for (int i = 0; i < WII_GX_XF_INPUTS && same; i++) if (x->in[i].cnt) same = !memcmp(d + x->in[i].off + (size_t)idx[a] * x->in[i].stride, d + x->in[i].off + (size_t)idx[b] * x->in[i].stride, x->in[i].stride);
            CHECK(!same, "vertices %u and %u of %u are equal", idx[a], idx[b], nv);
        }
    for (unsigned a = 1; a < ni; a++) for (unsigned b = 0; b < a; b++) if (idx[a] == idx[b]) { twins++; break; }
}
static void be_xf(void* u, const WiiPicaState* s, const WiiGxXf* x, const uint8_t* d, unsigned nv, const uint16_t* idx, unsigned ni)
{
    if (d >= pool && d < pool + sizeof pool) {
        for (int i = 0; i < WII_GX_XF_INPUTS; i++) if (x->in[i].cnt && n_wait < 4096) { wait_for[n_wait].p = d + x->in[i].off; wait_for[n_wait++].n = (size_t)x->in[i].stride * nv; }
        if (n_wait < 4096) { wait_for[n_wait].p = (const uint8_t*)idx; wait_for[n_wait++].n = 2 * (size_t)ni; }
        parts(n_wait > 4000);
        if (ndraw % 5 == 0) parts_check(x, d, nv, idx, ni);
    }
    static const uint8_t fs[4] = {1, 1, 2, 4};
    (void)u; ndraw++; from_pool += d >= pool && d < pool + sizeof pool;
    /* hash: exactly this order; set_hash: the triangles that have an area, as a set (a kept run may have them in another order, wii_xf_order.h) */
    uint64_t was = hash, corner[3], tri = 0;
    hash = SEED; mix(x->xfm, 4 * 4 * 3); mix(x->us, sizeof x->us); mix(x->pscale, 16);
    set_hash = join(set_hash, hash); was = join(was, join(hash, ni));
    for (unsigned k = 0; k < ni; k++) {
        if (idx[k] >= nv) { CHECK(0, "index %u of %u vertices", idx[k], nv); return; }
        hash = SEED;
        for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
            const WiiGxXfInput* in = &x->in[i];
            if (in->cnt) mix(d + in->off + (size_t)idx[k] * in->stride, (size_t)fs[in->fmt] * in->cnt); else mix(in->fixed, 16);
        }
        was = join(was, corner[k % 3] = hash);
        if (k % 3 == 2 && corner[0] != corner[1] && corner[0] != corner[2] && corner[1] != corner[2]) tri += join(join(corner[0], corner[1]), corner[2]);
    }
    set_hash = join(set_hash, tri); hash = was;
    /* the texture against a fresh conversion of what is in RAM now */
    static uint8_t lin[32 * 32 * 4], now[32 * 32 * 4]; uint8_t avg[4];
    const WiiGxTex* t = s->ntex == 1 ? s->tex[0].tex : NULL;
    bound = t ? t->handle : NULL;
    if (!t || !t->data || t->w != 32 || t->h != 32) { CHECK(0, "no texture"); return; }
    wii_gx_decode_texture(ram + A_TEX + 0x1000 * cur_tex, 4, 32, 32, NULL, lin);
    const unsigned pf = wii_gx_pick_format(lin, 32 * 32, avg);
    wii_gx_tile(lin, 32, 32, now, 32, 32, pf);
    tex_late += pf != t->fmt || memcmp(now, t->data, wii_gx_pica_bytes(pf, 32, 32)) != 0;
}
static void be_draw(void* u, const WiiPicaState* s, const WiiPicaVtx* v, unsigned nv, const uint16_t* i, unsigned ni) { (void)u; (void)s; (void)v; (void)nv; (void)i; (void)ni; CHECK(0, "a draw not on the GPU path"); }
static void be_copy(void* u, const WiiGxCopy* c, int d) { (void)u; (void)d; if (c->to_xfb) parts(1); if (!c->to_xfb && c->tex) copied = c->tex->handle; }
static void* be_talloc(void* u, unsigned w, unsigned h, unsigned f, uint8_t** d) { (void)u; return *d = malloc(wii_gx_pica_bytes(f, w, h)); }
static void be_tfree(void* u, void* h) { (void)u; free(h); }
static uint8_t* be_pool(void* u, size_t* n) { (void)u; *n = pool_size; return pool; }

static uint8_t fifo[1 << 16]; static size_t fn;
static void w8(uint32_t v) { fifo[fn++] = (uint8_t)v; }
static void w32(uint32_t v) { w8(v >> 24); w8(v >> 16); w8(v >> 8); w8(v); }
static void bp(unsigned r, uint32_t v) { w8(0x61); w32(r << 24 | (v & 0xFFFFFF)); }
static void cp(unsigned r, uint32_t v) { w8(8); w8(r); w32(v); }
static uint32_t fu(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void xf1(unsigned a, uint32_t v) { w8(0x10); w32(a); w32(v); }
static void send(void) { wii_gx_run(fifo, fn); fn = 0; }
static void put32(uint32_t a, uint32_t v) { ram[a] = (uint8_t)(v >> 24); ram[a + 1] = (uint8_t)(v >> 16); ram[a + 2] = (uint8_t)(v >> 8); ram[a + 3] = (uint8_t)v; }
static int muted;               /* the next changes are not reported */
static void touch(uint32_t a, uint32_t n) { if (!muted) wii_gx_touch(0x80000000u + a, n); }

static unsigned dl_len(int l) { return 1 + 2 + 2 * (unsigned)(6 + 3 * (l % 5)); }
static void fill_pos(int l) { for (int i = 0; i < 64 * 3; i++) put32(A_POS + 0x1000u * (unsigned)l + 4 * (unsigned)i, fu((float)(int)(rnd() % 2000) / 8 - 125)); touch(A_POS + 0x1000u * (unsigned)l, 768); }
static void fill_tc(int l) { for (int i = 0; i < 64 * 2; i++) put32(A_TC + 0x1000u * (unsigned)l + 4 * (unsigned)i, fu((float)(rnd() % 64) / 32)); touch(A_TC + 0x1000u * (unsigned)l, 512); }
static void fill_dl(int l)
{
    uint8_t* p = ram + A_DL + 0x400 * l; const unsigned n = 6 + 3 * (unsigned)(l % 5);
    *p++ = 0x90; *p++ = 0; *p++ = (uint8_t)n;
    for (unsigned i = 0; i < n; i++) {
        const uint32_t r = rnd();
        if (i && r % 3 == 0) { const uint8_t* q = p - 2 * (1 + (r >> 8) % i); p[0] = q[0]; p[1] = q[1]; } else { p[0] = r >> 8 & 63; p[1] = r >> 16 & 63; }      /* a third: one of the vertices before */
        p += 2;
    }
    touch(A_DL + 0x400u * (unsigned)l, dl_len(l));
}
static void fill_tex(int t, int one) { uint8_t* p = ram + A_TEX + 0x1000 * t; if (one) p[2 * (rnd() % 1024)] ^= 0x55; else for (int i = 0; i < 2048; i++) p[i] = (uint8_t)rnd(); touch(A_TEX + 0x1000u * (unsigned)t, 2048); }

static const WiiGxBackend* other_be;            /* test_wii_gx_state.c */
static void setup(int cache, size_t poolb)
{
    static WiiGxBackend be; memset(&be, 0, sizeof be);
    be.draw = be_draw; be.copy = be_copy; be.tex_alloc = be_talloc; be.tex_free = be_tfree; be.xf_alloc = be_alloc; be.xf_draw = be_xf; be.vc_pool = be_pool;
    pool_size = poolb; wii_gx_opt_vcache = cache; wii_gx_ram_reported = cache; muted = 0;
    memset(ram, 0, sizeof ram); rs = 12345;
    wii_gx_init(other_be ? other_be : &be, ram_fn, 8 << 20);
    for (int l = 0; l < LISTS; l++) { fill_pos(l); fill_tc(l); fill_dl(l); }
    for (int t = 0; t < TEXS; t++) fill_tex(t, 0);
    bp(0x20, 342 << 12 | 342); bp(0x21, (342 + 639) << 12 | (342 + 527)); bp(0x41, 1 << 3 | 1 << 4); bp(0x40, 0); bp(0xF3, 7 << 16 | 7 << 19);
    bp(0xF6, 1 << 2); bp(0xF7, 2 | 3 << 2); for (unsigned i = 0; i < 16; i++) bp(0x10 + i, 0);
    bp(0x00, 1 | 1 << 4); bp(0xFE, 0xFFF); bp(0x28, 1 << 6);
    bp(0xC0, 15 | 15 << 4 | 15 << 8 | 8 << 12 | 1 << 19); bp(0xC1, 7 << 4 | 7 << 7 | 7 << 10 | 4 << 13 | 1 << 19);
    for (unsigned i = 0; i < 12; i++) xf1(i, fu(i % 5 == 0 ? 1.0f : 0.0f));
    for (unsigned i = 0; i < 12; i++) xf1(0x78 + i, fu(i % 5 == 0 ? 1.0f : 0.0f));      /* row 30: texcoord matrix */
    xf1(0x101A, fu(320)); xf1(0x101B, fu(-264)); xf1(0x101C, fu(16777215)); xf1(0x101D, fu(662)); xf1(0x101E, fu(606)); xf1(0x101F, fu(16777215));
    xf1(0x1020, fu(0.01f)); xf1(0x1021, 0); xf1(0x1022, fu(0.01f)); xf1(0x1023, 0); xf1(0x1024, fu(-0.001f)); xf1(0x1025, fu(-1)); xf1(0x1026, 1);
    xf1(0x1009, 1); xf1(0x100C, 0xFFFFFFFF); xf1(0x100E, 0); xf1(0x1010, 0); xf1(0x103F, 1); xf1(0x1040, 5 << 7); xf1(0x1050, 0);
    xf1(0x1018, 30 << 6); cp(0x30, 30 << 6); cp(0x40, 0);
    cp(0x50, 2 << 9); cp(0x60, 2); cp(0x70, 1 | 4 << 1 | 1 << 21 | 4 << 22); cp(0x80, 0); cp(0x90, 0);      /* POS idx8 xyz f32, TEX0 idx8 st f32 */
    cp(0xB0, 12); cp(0xB4, 8);
    send();
}
static uint64_t frame(int f)
{
    hash = set_hash = SEED;
    for (int l = 0; l < LISTS; l++) {
        const int t = (l + f / 100) % TEXS;
        cp(0xA0, A_POS + 0x1000u * (unsigned)l); cp(0xA4, A_TC + 0x1000u * (unsigned)l);
        bp(0x88, 31 | 31 << 10 | 4 << 20); bp(0x94, (A_TEX + 0x1000u * (unsigned)t) >> 5); bp(0x80, 0);
        xf1(3, fu((float)(f % 7 + l)));          /* the matrix changes every frame: not part of what is kept */
        w8(0x40); w32(0x80000000u + A_DL + 0x400u * (unsigned)l); w32((dl_len(l) + 31) & ~31u);
        cur_tex = t; send();
    }
    bp(0x49, 0); bp(0x4A, 639 | 455 << 10); bp(0x52, 1 << 14 | 1 << 11);
    send();
    return hash;
}
static void change(void)
{
    const uint32_t r = rnd();
    if (r % 3) return;
    const int l = (int)(rnd() % LISTS);
    switch (r >> 8 & 7) {
    case 0: case 1: fill_pos(l); break;
    case 2: fill_tc(l); break;
    case 3: fill_dl(l); break;
    case 4: fill_tex(l % TEXS, 0); break;
    default: fill_tex(l % TEXS, 1); break;       /* one texel: the sampled hash alone would miss most of these */
    }
}
static uint64_t want[FRAMES], want_set[FRAMES];
int main(void)
{
    if (!freopen("/dev/null", "w", stderr)) return 2;    /* the reports of the negative cases */
    setup(0, 0);
    for (int f = 0; f < FRAMES; f++) { want[f] = 0; if (f > 5) change(); wii_gx_opt_vc_check = 0; want[f] = frame(f); want_set[f] = set_hash; }
    const WiiGxStats* s = wii_gx_stats();
    CHECK(ndraw == FRAMES * LISTS && from_pool == 0 && s->vc_hits == 0, "without the cache: %u draws, %u from the pool", ndraw, from_pool);
    int moved = 0; for (int f = 1; f < FRAMES; f++) moved += want[f] != want[f - 1];
    CHECK(moved > FRAMES / 2, "the scene hardly changes (%d)", moved);
    wii_gx_shutdown();
    /* 1. reported changes: the same picture data, with room for everything, with a pool that keeps filling up, check mode */
    static const struct { size_t pool; int check; const char* n; } cs[4] = {{3 << 20, 0, "cache"}, {4 << 10, 0, "4 KB pool"}, {0, 0, "empty pool"}, {3 << 20, 1, "check mode"}};
    unsigned long others = 0;
    unsigned long long hits = 0, quiet = 0;
    for (int way = 0; way < 2; way++) for (int c = 0; c < 4; c++) {            /* way 0: every run as the game has it; 1: in the order the GPU reads well, the same triangles */
        wii_gx_opt_order = way; setup(1, cs[c].pool); wii_gx_opt_vc_check = cs[c].check; from_pool = 0; tex_late = 0;
        int bad = 0, first = -1;
        for (int f = 0; f < FRAMES; f++) { if (f > 5) change(); const uint64_t h = frame(f); others += h != want[f]; if ((way ? set_hash != want_set[f] : h != want[f]) && !bad++) first = f; }
        s = wii_gx_stats();
        CHECK(!bad, "%s: %d of %d frames differ, first %d", cs[c].n, bad, FRAMES, first);
        CHECK(!tex_late, "%s: %u draws with an old texture", cs[c].n, tex_late);
        CHECK(!s->vc_stale && !s->tex_stale, "%s: %llu lists / %llu textures changed without a report", cs[c].n, (unsigned long long)s->vc_stale, (unsigned long long)s->tex_stale);
        if (c == 0) { hits = s->vc_hits; quiet = s->tex_quiet; CHECK(from_pool > FRAMES * LISTS / 2 && s->tex_quiet > FRAMES, "cache: only %u draws from the pool, %llu quiet textures", from_pool, (unsigned long long)s->tex_quiet); }
        if (c == 1) CHECK(s->vc_full > 0 && s->vc_resets > 0, "4 KB pool: full %llu, emptied %llu", (unsigned long long)s->vc_full, (unsigned long long)s->vc_resets);
        if (c == 3) CHECK(s->vc_checks > FRAMES && s->tex_checks > FRAMES && !s->vc_hits, "check mode: %llu lists, %llu textures compared", (unsigned long long)s->vc_checks, (unsigned long long)s->tex_checks);
        wii_gx_opt_vc_check = 0; wii_gx_shutdown();
    }
    CHECK(others > FRAMES, "no run is in another order (%lu)", others);
    /* a texture whose pages are reported every frame for other reasons: sampled again, a changed texel at most 32 frames late */
    setup(1, 3 << 20); tex_late = 0;
    for (int f = 0; f < 100; f++) { for (int t = 0; t < TEXS; t++) touch(A_TEX + 0x1000u * (unsigned)t + 0x900, 64); if (f == 40) for (int t = 0; t < TEXS; t++) fill_tex(t, 1); frame(0); if (f == 39) CHECK(!tex_late, "old texture"); if (f == 74) tex_late = 0; }
    s = wii_gx_stats();
    CHECK(!tex_late, "changed texel in busy pages: still old after 34 frames");
    CHECK(s->tex_hashed_bytes < 2048ull * TEXS * 24, "busy pages: %llu bytes hashed", (unsigned long long)s->tex_hashed_bytes);
    wii_gx_shutdown();
    /* 2. a change nobody reports: seen at once by the check mode, else by the periodic comparison */
    static const char* const what[4] = {"positions", "texcoords", "display list", "texture"};
    int latest = 0;
    for (int k = 0; k < 8; k++) {
        setup(1, 3 << 20); wii_gx_opt_vc_check = k >> 2;
        for (int f = 0; f < 10; f++) frame(0);
        muted = 1;
        if ((k & 3) == 0) fill_pos(3); else if ((k & 3) == 1) fill_tc(3); else if ((k & 3) == 2) fill_dl(3); else fill_tex(3, 0);
        muted = 0;
        s = wii_gx_stats();
        int f = 0; while (f < 400 && !s->vc_stale && !s->tex_stale) { frame(0); f++; }
        CHECK(((k & 3) == 3 ? s->tex_stale : s->vc_stale) == 1, "unreported %s (check mode %d): not found in %d frames", what[k & 3], k >> 2, f);
        CHECK(k >> 2 ? f == 1 : f > 1 && f <= 320, "unreported %s (check mode %d): found after %d frames", what[k & 3], k >> 2, f);
        if (f > latest) latest = f;
        wii_gx_opt_vc_check = 0; wii_gx_shutdown();
    }
    /* 3. EFB copies into texture addresses: from then on a draw with that address gets the copy, the others still their own */
    setup(1, 3 << 20); frame(0);
    const void* own[TEXS]; const void* cop[TEXS];
    for (int t = 0; t <= TEXS; t++) {
        for (int q = 0; q < TEXS; q++) {
            bp(0x94, (A_TEX + 0x1000u * (unsigned)q) >> 5); cur_tex = q;
            w8(0x40); w32(0x80000000u + A_DL); w32((dl_len(0) + 31) & ~31u); bound = NULL; send();
            if (!t) own[q] = bound;
            CHECK(bound && bound == (q < t ? cop[q] : own[q]), "after %d EFB copies: texture %d is not %s", t, q, q < t ? "the copy" : "its own");
        }
        if (t == TEXS) break;
        copied = NULL;
        bp(0x49, 0); bp(0x4A, 31 | 31 << 10); bp(0x4B, (A_TEX + 0x1000u * (unsigned)t) >> 5); bp(0x52, 0); send();
        cop[t] = copied;
        CHECK(copied && copied != own[t], "EFB copy %d has no texture of its own", t);
    }
    wii_gx_shutdown();
    tex_late = 0;
    CHECK(parts_ok > 1000 && twins > 10000, "only %lu runs with parts compared, %lu indices shared", parts_ok, twins);
    CHECK(part_draws > 10000 && part_bytes > 100000, "parts of the pool: %lu draws, %lu bytes", part_draws, part_bytes);
    printf("vertex cache + texture reports: %d checks, %d failures; %d frames of %d lists, %llu runs from the cache, %llu texture checks skipped; an unreported change repaired after at most %d frames; "
           "the GPU's view of the pool brought up to date %lu times (%.0f KB) for %lu arrays\n",
           checks, fails, FRAMES, LISTS, hits, quiet, latest, part_calls, (double)part_bytes / 1024, part_draws);
    return fails != 0;
}
