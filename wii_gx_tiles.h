/* wii_gx_tiles.h - tiles that move inside a tile sheet: coins, ? blocks (2026-12-23, "the coins do not turn"). Part of wii_gx.c.
 * The game draws a 32 x 32 quad beside the picture and copies it with GXCopyTex into the MIDDLE of the level's 1024 x 1024 sheet, for every
 * moving tile in every frame. Such a copy made a texture of its own here that nobody reads: the sheet stayed as it was loaded.
 * The game's function is replaced as a whole (nsmbw_hle.cpp 8010AD00): it says "this 32 x 32 picture goes to tile N of that sheet" through
 * BP registers the GX does not have, so in order with the draws, and the texels go into the decoded sheet. Guest RAM stays as it is.
 *   0x70 sheet >> 5   0x71 picture >> 5   0x72 tile: do it
 *   0x73 address >> 5 of a picture the game renders (the coins: a 3D model, in 64 positions), 0x74 its name (WII_GX_TILE_*): what is there from
 *        now on; with WII_GX_TILE_DRAWN its copy follows and the texels are kept under this name. A name that is kept (wii_gx_tile_known)
 *        need not be rendered again.
 * The GPU may still draw the frame before while a tile is written: it then shows this tile one step early. */
#define TILE_N 32u                       /* texels */
#define TILE_PATCHES 64
#define TILE_SRCS 4
#define TILE_NAMES (WII_GX_TILE_KINDS * WII_GX_TILE_STEPS)
static struct {
    struct { uint32_t name, gen; uint16_t px[TILE_N * TILE_N]; } *kept;  /* TILE_NAMES of them; name 0: empty; gen counts the texels taken. Written by GX's thread, name read by the game's */
    struct { uint32_t addr, name, took; int last; } src[TILE_SRCS];      /* rendered pictures; last: kept[] that came last, -1 */
    struct TilePatch { uint32_t sheet, frame; uint16_t tile; uint8_t on; uint64_t id; uint16_t px[TILE_N * TILE_N]; } *patch;
} g_tiles;

int wii_gx_tile_known(uint32_t name)     /* any thread */
{
    const uint32_t k = name & (TILE_NAMES - 1);
    if (!__atomic_load_n(&g_tiles.kept, __ATOMIC_ACQUIRE)) return 0;
    return __atomic_load_n(&g_tiles.kept[k].name, __ATOMIC_ACQUIRE) == ((name & WII_GX_TILE_NAME) | 0x80000000u);
}
static uint16_t tile_5a3(const uint8_t c[4])         /* RGBA8 -> GX RGB5A3 as the copy stores it */
{
    if (c[3] >= 0xE0) return (uint16_t)(0x8000u | (c[0] >> 3) << 10 | (c[1] >> 3) << 5 | c[2] >> 3);
    return (uint16_t)((c[3] >> 5) << 12 | (c[0] >> 4) << 8 | (c[1] >> 4) << 4 | c[2] >> 4);
}
/* the texels of a rendered picture have come: t's data / px under this name */
static void tile_take(uint32_t name, uint32_t addr, const WiiGxTex* t, const uint8_t* texels)
{
    if (!g_tiles.kept || !name || !texels || t->iw != TILE_N || t->ih != TILE_N || t->fmt != WII_PICA_TEX_RGBA8) return;
    const unsigned k = name & (TILE_NAMES - 1);
    WiiGxTex q = *t;
    q.data = (uint8_t*)(uintptr_t)texels;
    for (unsigned y = 0; y < TILE_N; y++)
        for (unsigned x = 0; x < TILE_N; x++) { uint8_t c[4]; wii_gx_texel(&q, x, y, c); g_tiles.kept[k].px[y * TILE_N + x] = tile_5a3(c); }
    g_tiles.kept[k].gen++;
    __atomic_store_n(&g_tiles.kept[k].name, (name & WII_GX_TILE_NAME) | 0x80000000u, __ATOMIC_RELEASE);
    for (int i = 0; i < TILE_SRCS; i++) if (g_tiles.src[i].addr == addr) g_tiles.src[i].last = (int)k;
    G.stats.tiles_taken++;
}
/* formats that can hold a tile's colours and its transparent parts */
static int tile_fmt_ok(unsigned f) { return f == WII_PICA_TEX_RGBA8 || f == WII_PICA_TEX_RGBA5551 || f == WII_PICA_TEX_RGBA4; }
/* one patch into a decoded sheet, all levels. told: the backend is to know (else the whole texture is uploaded after it) */
static void tile_put(TexEntry* e, const struct TilePatch* p, int told)
{
    const unsigned x = (p->tile & 31u) * TILE_N, y = (p->tile >> 5) * TILE_N, f = e->tex.fmt;
    if (!e->tex.data || !tile_fmt_ok(f) || y + TILE_N > e->h || x + TILE_N > e->w || e->tex.w != e->w || e->tex.h != e->h) return;
    uint32_t lin[TILE_N * TILE_N];
    uint8_t out[TILE_N * TILE_N * 4] __attribute__((aligned(4)));
    for (unsigned i = 0; i < TILE_N * TILE_N; i++) lin[i] = tf_w5a3(p->px[i]);
    unsigned w = TILE_N, h = TILE_N, sw = e->tex.w, sh = e->tex.h, sx = x, sy = y;
    size_t base = 0;
    const size_t tb = wii_gx_pica_bytes(f, 8, 8);
    for (unsigned l = 0;; l++) {
        tf_tile(lin, w, h, out, w, h, f, tf_tab(f));
        for (unsigned r = 0; r < h / 8; r++) {               /* rows of 8 x 8 blocks go up */
            const size_t at = base + ((size_t)(sh / 8 - 1 - (sy / 8 + h / 8 - 1 - r)) * (sw / 8) + sx / 8) * tb, n = w / 8 * tb;
            memcpy(e->tex.data + at, out + r * n, n);
            if (told && G.be.tex_update) G.be.tex_update(G.be.user, e->tex.handle, (unsigned)at, (unsigned)n);
        }
        if (l == e->tex.levels || w == 8) break;
        base += wii_gx_pica_bytes(f, sw, sh);
        unsigned a = w, b = h;
        tf_halve(lin, &a, &b);
        w = a; h = b; sw >>= 1; sh >>= 1; sx >>= 1; sy >>= 1;
    }
    if (told && !G.be.tex_update && G.be.tex_upload) G.be.tex_upload(G.be.user, e->tex.handle);
    e->tex.id = mix64(e->tex.id, p->id ^ p->tile) | 1u;
}
static int tiles_in(uint32_t sheet)                  /* tiles have been put into this sheet lately */
{
    if (g_tiles.patch) for (int i = 0; i < TILE_PATCHES; i++)
        if (g_tiles.patch[i].on && g_tiles.patch[i].sheet == sheet && (uint32_t)G.stats.frames - g_tiles.patch[i].frame <= 2u) return 1;
    return 0;
}
static void tiles_again(TexEntry* e)                 /* e has just been decoded: from guest RAM, which has the tiles as loaded */
{
    for (int i = 0; i < TILE_PATCHES; i++)
        if (g_tiles.patch[i].on && g_tiles.patch[i].sheet == e->addr && (uint32_t)G.stats.frames - g_tiles.patch[i].frame <= 2u) tile_put(e, &g_tiles.patch[i], 0);
}
static int tiles_make(void)
{
    if (!g_tiles.patch) g_tiles.patch = calloc(TILE_PATCHES, sizeof *g_tiles.patch);
    if (!g_tiles.kept) {
        void* const k = calloc(TILE_NAMES, sizeof *g_tiles.kept);
        for (int i = 0; i < TILE_SRCS; i++) { g_tiles.src[i].addr = 0; g_tiles.src[i].last = -1; }
        __atomic_store_n(&g_tiles.kept, k, __ATOMIC_RELEASE);
    }
    return g_tiles.patch && g_tiles.kept;
}
static void tiles_drop(void)             /* wii_gx_init: nothing is known */
{
    if (g_tiles.patch) memset(g_tiles.patch, 0, TILE_PATCHES * sizeof *g_tiles.patch);
    if (g_tiles.kept) memset(g_tiles.kept, 0, TILE_NAMES * sizeof *g_tiles.kept);
    for (int i = 0; i < TILE_SRCS; i++) { g_tiles.src[i].addr = 0; g_tiles.src[i].last = -1; g_tiles.src[i].took = 0; }
}
/* BP 0x74 */
static void tile_source(uint32_t v)
{
    const uint32_t addr = G.bp[0x73] << 5;
    int s = 0;
    if (!tiles_make()) return;
    while (s < TILE_SRCS && g_tiles.src[s].addr != addr) s++;
    if (s == TILE_SRCS) {
        for (s = 0; s < TILE_SRCS - 1 && g_tiles.src[s].addr; s++) {}
        if (g_tiles.src[s].addr) { memmove(&g_tiles.src[0], &g_tiles.src[1], (TILE_SRCS - 1) * sizeof g_tiles.src[0]); s = TILE_SRCS - 1; }
        g_tiles.src[s].addr = addr; g_tiles.src[s].took = 0; g_tiles.src[s].last = -1;
    }
    g_tiles.src[s].name = v & WII_GX_TILE_NAME;
    if (v & WII_GX_TILE_DRAWN) efb_entry(addr)->tile = (v & WII_GX_TILE_NAME) | 0x80000000u;
}
/* BP 0x72 */
static void tile_blit(uint32_t v)
{
    const uint32_t sheet = G.bp[0x70] << 5, from = G.bp[0x71] << 5;
    const unsigned tile = v & 1023u;
    if (!tiles_make()) return;
    uint64_t id = 0;
    const uint16_t* px = NULL;
    const uint8_t* ram = NULL;
    int s = 0;
    while (s < TILE_SRCS && !(from && g_tiles.src[s].addr == from)) s++;
    if (s < TILE_SRCS) {
        for (int i = 0; i < G.n_efb; i++) {          /* has the backend given texels back? */
            WiiGxTex* const t = &G.efb[i].tex;
            if (G.efb[i].addr != from || t->data || !t->px || t->px_gen == g_tiles.src[s].took) continue;
            g_tiles.src[s].took = t->px_gen;
            tile_take(t->px_tile, from, t, t->px);
        }
        const unsigned want = g_tiles.src[s].name & (TILE_NAMES - 1);
        const int k = g_tiles.kept[want].name == (g_tiles.src[s].name | 0x80000000u) ? (int)want : g_tiles.src[s].last;       /* not there yet: the newest one */
        if (k < 0) return;
        px = g_tiles.kept[k].px; id = mix64(mix64(0x711E0000u, g_tiles.kept[k].name), g_tiles.kept[k].gen);       /* another picture, another id */
    } else {
        wii_gx_ram_kind = WII_GX_RAM_TEXTURE;
        ram = ram_ptr(from, TILE_N * TILE_N * 2);
        if (!ram) { G.stats.approx[WII_GX_APPROX_RAM]++; return; }
        id = hash_bytes(ram, TILE_N * TILE_N * 2) | 1u;
    }
    struct TilePatch* p = NULL, *old = &g_tiles.patch[0];
    for (int i = 0; i < TILE_PATCHES && !p; i++) {
        struct TilePatch* const q = &g_tiles.patch[i];
        if (q->on && q->sheet == sheet && q->tile == tile) p = q;
        else if (old->on && (!q->on || (int32_t)(q->frame - old->frame) < 0)) old = q;
    }
    const int same = p && p->id == id && (uint32_t)G.stats.frames - p->frame <= 2u;
    if (!p) { p = old; p->sheet = sheet; p->tile = (uint16_t)tile; p->on = 1; }
    p->frame = (uint32_t)G.stats.frames; p->id = id;
    G.stats.tile_blits++;
    if (same) return;
    if (px) memcpy(p->px, px, sizeof p->px);
    else for (unsigned y = 0; y < TILE_N; y++) for (unsigned x = 0; x < TILE_N; x++)       /* 4 x 4 blocks */
        p->px[y * TILE_N + x] = be16(ram + ((y / 4 * (TILE_N / 4) + x / 4) * 16 + (y & 3) * 4 + (x & 3)) * 2);
    G.stats.tile_writes++;
    for (unsigned h = 1024; h >= 256; h /= 2)
        for (int i = G.bucket[tex_bucket(sheet, 1024, h, 5)]; i >= 0; i = TE(i)->next)
            if (TE(i)->addr == sheet && TE(i)->w == 1024 && TE(i)->h == h && TE(i)->fmt == 5) tile_put(TE(i), p, 1);
}
