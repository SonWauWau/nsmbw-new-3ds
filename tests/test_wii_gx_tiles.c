/* test_wii_gx_tiles.c - tiles that move inside a tile sheet (wii_gx_tiles.h): coins, ? blocks. The sheet's texture must be, byte for byte and in
 * every level, what comes out when the tiles are written into the sheet in guest RAM and the whole sheet is decoded anew; a backend that
 * copies only the ranges it is told about must have the same bytes. Rendered pictures (the coins) come from a backend that gives texels
 * back at once, later, or never. Also: a picture the game leaves out itself (BP 0x75). gcc -std=gnu11 -I. wii_gx.c test_wii_gx_tiles.c -lm */
#include "wii_gx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int fails; static unsigned long checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (fails++ < 12) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
#define RAM 0x1000000u
#define SHEET 0x200000u          /* 1024 x 1024 RGB5A3 */
#define COPY_ 0x600000u          /* the same with the tiles written in */
#define PICS 0x100000u           /* 32 x 32 RGB5A3 pictures, 2 KB each */
#define COIN 0x180000u           /* where the game would render a coin */
static uint8_t ram[RAM];
static uint32_t rs = 12345;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }

/* ---- backend */
typedef struct { unsigned w, h, f, levels; uint8_t *d, *gpu; size_t n; } Tex;
static const WiiPicaState* seen; static WiiPicaState last; static int draws, begins, xfbs, xfb_drawn, texcopies, texcopies_drawn, updates, uploads;
static int px_mode, texupdate = 1;                 /* px_mode 0: texels at once, 1: with the next copy, 2: never */
static uint8_t px_now[64 * 64 * 4], px_wait[64 * 64 * 4]; static WiiGxTex* wait_t; static uint32_t wait_name;
static uint16_t coin[2 * 64][1024]; static uint8_t coin_ok[2 * 64];     /* what the texels of a name are as RGB5A3 */
static int be_begin(void* u) { (void)u; begins++; return 1; }
static void be_draw(void* u, const WiiPicaState* s, const WiiPicaVtx* v, unsigned nv, const uint16_t* i, unsigned ni) { (void)u; (void)v; (void)nv; (void)i; (void)ni; last = *s; seen = &last; draws++; }
static void* alloc_mips(void* u, unsigned w, unsigned h, unsigned f, unsigned levels, uint8_t** d)
{
    (void)u; Tex* t = calloc(1, sizeof *t); t->w = w; t->h = h; t->f = f; t->levels = levels; t->n = wii_gx_mip_bytes(f, w, h, levels);
    *d = t->d = calloc(1, t->n); t->gpu = calloc(1, t->n); return t;
}
static void* be_talloc(void* u, unsigned w, unsigned h, unsigned f, uint8_t** d) { return alloc_mips(u, w, h, f, 0, d); }
static void be_upload(void* u, void* p) { (void)u; Tex* t = p; memcpy(t->gpu, t->d, t->n); uploads++; }
static void be_update(void* u, void* p, unsigned at, unsigned n) { (void)u; Tex* t = p; CHECK(at + n <= t->n, "range %u + %u of %zu", at, n, t->n); memcpy(t->gpu + at, t->d + at, n); updates++; }
static void be_tfree(void* u, void* p) { (void)u; Tex* t = p; if (t) { free(t->d); free(t->gpu); free(t); } }
static uint16_t to_5a3(const uint8_t c[4])
{
    if (c[3] >= 224) return (uint16_t)(0x8000 | c[0] / 8 * 1024 | c[1] / 8 * 32 | c[2] / 8);
    return (uint16_t)(c[3] / 32 * 4096 | c[0] / 16 * 256 | c[1] / 16 * 16 | c[2] / 16);
}
static void hand(WiiGxTex* t, uint32_t name, const uint8_t* px)       /* the texels have come */
{
    static uint8_t keep[64 * 64 * 4];
    WiiGxTex q = *t; q.data = (uint8_t*)(uintptr_t)px;
    for (unsigned y = 0; y < 32; y++) for (unsigned x = 0; x < 32; x++) { uint8_t p[4]; wii_gx_texel(&q, x, y, p); coin[name & 127][y * 32 + x] = to_5a3(p); }
    memcpy(keep, px, sizeof keep); t->px = keep; t->px_gen++; t->px_tile = name;
}
static void be_copy(void* u, const WiiGxCopy* c, int drawn)
{
    (void)u;
    if (c->to_xfb) { xfbs++; xfb_drawn += drawn; return; }
    texcopies++; texcopies_drawn += drawn;
    if (!c->tex) return;
    c->tex->data = NULL;
    if (!drawn || c->tex->want_px != 2) return;
    const uint32_t name = c->tex->px_tile_next;
    for (size_t i = 0; i < sizeof px_now; i++) px_now[i] = (uint8_t)rnd();
    for (size_t i = 0; i < sizeof px_now; i += 4) if (rnd() & 1) px_now[i] = 255;       /* alpha first (PICA) */
    if (px_mode == 0) hand(c->tex, name, px_now);
    if (px_mode == 1) { if (wait_t) hand(wait_t, wait_name, px_wait); memcpy(px_wait, px_now, sizeof px_wait); wait_t = c->tex; wait_name = name; }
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
static float shift;              /* a coin in another position is another drawing: the same one again is not copied (wii_gx_opt_skip) */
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
static uint8_t* sheet_at(uint32_t base, unsigned tile, unsigned x, unsigned y)      /* a 16-bit texel in 4 x 4 blocks */
{
    const unsigned X = (tile & 31) * 32 + x, Y = (tile >> 5) * 32 + y;
    return ram + base + ((Y / 4 * 256 + X / 4) * 16 + (Y & 3) * 4 + (X & 3)) * 2;
}
static void put16(uint8_t* p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }

int main(void)
{
    static const uint8_t names[] = {0, 1, 5, 63, 64, 127};
    for (int mode = 0; mode < 6; mode++) {           /* px_mode, with / without tex_update */
        px_mode = mode % 3; texupdate = mode < 3;
        WiiGxBackend be; memset(&be, 0, sizeof be);
        be.frame_begin = be_begin; be.draw = be_draw; be.copy = be_copy; be.tex_alloc = be_talloc; be.tex_alloc_mips = alloc_mips; be.tex_free = be_tfree; be.tex_upload = be_upload;
        if (texupdate) be.tex_update = be_update;
        wait_t = NULL; memset(coin_ok, 0, sizeof coin_ok);
        for (uint32_t i = 0; i < 1024 * 1024 * 2; i += 2) { const uint32_t v = rnd(); put16(ram + SHEET + i, v & 1 ? v >> 8 | 0x8000 : v >> 8 & 0x7FFF); }
        memcpy(ram + COPY_, ram + SHEET, 1024 * 1024 * 2);
        for (uint32_t i = 0; i < 16 * 2048; i++) ram[PICS + i] = (uint8_t)rnd();
        wii_gx_init(&be, ram_fn, 32u << 20); setup();
        updates = uploads = 0;
        unsigned tiles[12], n = 12; int last_name = -1; unsigned pic[12];
        for (unsigned i = 0; i < n; i++) tiles[i] = i == 0 ? 0 : i == 1 ? 1023 : 40 + i * 71;
        for (int f = 0; f < 40; f++) {
            if (f == 20) for (uint32_t i = 0; i < 1024 * 1024 * 2; i++) { ram[SHEET + i] ^= 0x15; ram[COPY_ + i] ^= 0x15; }      /* the sheet is decoded again: the tiles must be in it */
            /* the coin of this step: rendered (into its own picture), or kept */
            const uint32_t name = 0x100u | names[(unsigned)f % sizeof names];
            const int known = wii_gx_tile_known(name);
            CHECK(known == coin_ok[name & 127] || px_mode == 1, "mode %d frame %d: known %d", mode, f, known);
            CHECK(!wii_gx_tile_known(name ^ 0x200u), "another level's picture is taken for this one");
            bp(0x73, COIN >> 5); bp(0x74, known ? name : name | WII_GX_TILE_DRAWN);
            if (!known) { shift = (float)(f + 1) / 256.0f; draw(SHEET); shift = 0; coin_copy(COIN); if (px_mode == 0) coin_ok[name & 127] = 1; }
            for (unsigned i = 0; i < n; i++) {
                const int is_coin = i < 4;
                pic[i] = is_coin ? 0 : (unsigned)(f / 3 + (int)i) % 16;
                const uint32_t from = is_coin ? COIN : PICS + 2048 * pic[i];
                bp(0x70, SHEET >> 5); bp(0x71, from >> 5); bp(0x72, tiles[i]);
            }
            flush();
            /* what the coin tiles show now: the wanted name if its texels are there, else the newest that came, else the sheet as it was */
            int shows = -1;
            if (wii_gx_tile_known(name)) shows = (int)(name & 127); else shows = last_name;
            for (int k = 0; k < 128; k++) if (px_mode == 1 && !wii_gx_tile_known(name) && wii_gx_tile_known(0x100u | (unsigned)k) && !coin_ok[k]) { coin_ok[k] = 1; shows = k; }
            if (wii_gx_tile_known(name)) coin_ok[name & 127] = 1;
            if (shows >= 0) last_name = shows;
            for (unsigned i = 0; i < n; i++) for (unsigned y = 0; y < 32; y++) for (unsigned x = 0; x < 32; x++) {
                if (i < 4) { if (shows >= 0) put16(sheet_at(COPY_, tiles[i], x, y), coin[shows][y * 32 + x]); }
                else memcpy(sheet_at(COPY_, tiles[i], x, y), ram + PICS + 2048 * pic[i] + ((y / 4 * 8 + x / 4) * 16 + (y & 3) * 4 + (x & 3)) * 2, 2);
            }
            const WiiGxTex* a = tex0(SHEET);
            CHECK(a && a->data && a->w == 1024 && a->h == 1024, "no sheet texture");
            if (!a || !a->data) break;
            const WiiGxTex ta = *a;
            const Tex* ga = ta.handle;
            CHECK(!memcmp(ga->gpu, ga->d, ga->n), "mode %d frame %d: the GPU's bytes are not the texture's", mode, f);
            const uint32_t fresh = 0x900000u + 0x1000u * (uint32_t)f;      /* another address: decoded, whatever the change detection thinks */
            memcpy(ram + fresh, ram + COPY_, 1024 * 1024 * 2);
            const WiiGxTex* b = tex0(fresh);
            CHECK(b && b->data && b->fmt == ta.fmt && b->levels == ta.levels, "the reference has another format");
            if (!b || !b->data || b->fmt != ta.fmt) break;
            const size_t bytes = wii_gx_mip_bytes(b->fmt, 1024, 1024, b->levels < ta.levels ? b->levels : ta.levels);
            if (memcmp(ta.data, b->data, bytes)) {
                size_t i = 0; while (ta.data[i] == b->data[i]) i++;
                CHECK(0, "mode %d frame %d: byte %zu of %zu differs (fmt %u, levels %u, coin shows %d)", mode, f, i, bytes, b->fmt, b->levels, shows);
            } else CHECK(1, "same");
            xfb();
        }
        const WiiGxStats* s = wii_gx_stats();
        CHECK(!s->bad_opcode && s->tile_blits == 40u * n - (px_mode == 2 ? 160 : 0) - (px_mode == 1 ? 4 : 0), "mode %d: %llu tiles", mode, (unsigned long long)s->tile_blits);
        CHECK(s->tile_writes < s->tile_blits, "every tile was written every frame");
        CHECK(px_mode == 2 ? s->tiles_taken == 0 : s->tiles_taken >= 5, "%llu pictures kept", (unsigned long long)s->tiles_taken);
        CHECK(texupdate ? updates > 100 : uploads > 100, "updates %d, uploads %d", updates, uploads);

        /* a picture the game leaves out itself */
        draw(SHEET); xfb();
        int d0 = draws, b0 = begins, x0 = xfb_drawn, x1 = xfbs, c0 = texcopies_drawn; const uint64_t r0 = s->redone, l0 = s->game_left;
        bp(0x75, 1); draw(SHEET); coin_copy(0x700000); xfb();
        CHECK(draws == d0 && begins == b0 && xfb_drawn == x0 && xfbs == x1 + 1 && texcopies_drawn == c0, "something of it was drawn");
        CHECK(s->game_left == l0 + 1 && !s->game_left_late && s->redone == r0 && s->copies_lost, "left %llu late %llu", (unsigned long long)s->game_left, (unsigned long long)s->game_left_late);
        draw(SHEET); xfb();
        CHECK(draws == d0 + 1 && begins == b0 + 1 && xfb_drawn == x0 + 1, "the next picture was not drawn");
        draw(SHEET); bp(0x75, 1); draw(SHEET); xfb();        /* too late: the picture is shown whole */
        CHECK(draws == d0 + 3 && xfb_drawn == x0 + 2 && s->game_left_late == 1 && s->game_left == l0 + 1, "told too late");
        wii_gx_shutdown();
    }
    printf("moving tiles, pictures the game leaves out: %lu checks, %d failed\n", checks, fails);
    return fails != 0;
}
