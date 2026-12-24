/*
 * test_wii_gx_tex.c - the PICA texture formats of wii_gx.c (wii_gx_pick_format, wii_gx_tile, wii_gx_texel).
 *
 * 1. Exactness and choice: random images, built exact for one format and then perturbed at random texels. For each
 *    image every candidate format is tried by brute force (tile it, read every texel back, padding included); the
 *    expected choice is the first exact one in wii_gx.c's order. wii_gx_pick_format must return exactly that, and
 *    its texels must read back equal to the image. Also: the mean it returns, padding = edge texels repeated.
 * 2. Byte layout: wii_gx_tile against devkitPro's tex3ds (an independent encoder, the one homebrew textures come
 *    from) for every format, on images exact for that format (no alpha 0: tex3ds zeroes the colour of those).
 *    wii_gx stores rows bottom-up, tex3ds top-down: tex3ds gets the image flipped. Skipped (and said so) if tex3ds
 *    is not installed (DEVKITPRO or ~/devkitpro).
 * 3. Smaller levels (wii_gx_tile_mips): number and bytes for every size (citro3d's formula C3D_TexCalcTotalSize), every texel of
 *    every level against the mean of the image's 2x2 / 4x4 texels made here from scratch (edge texels repeated, within the
 *    rounding of the format), nothing written outside the levels; and against tex3ds -m box (where each level lies, its rows'
 *    order, nibbles). 4. The same through wii_gx_run: textures the decoder makes for a stream of draws.
 * What this proves: the stored bytes are what tex3ds writes for the same texels, and wii_gx_texel (the host model
 * of the PICA's reading, used by wii_gx_soft.c) reads them back exactly. NOT proven here: that the PICA expands
 * fields the way wii_gx_texel does (bit replication, Citra's Convert*To8); that is Citra's and tex3ds's model.
 */
#include "wii_gx.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail, g_ok;
#define CHECK(c, ...) do { if (c) g_ok++; else { g_fail++; if (g_fail < 30) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } } while (0)

static uint64_t rs = 0x9E3779B97F4A7C15ull;
static unsigned rnd(unsigned n) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (unsigned)(rs % n); }

static const unsigned ORDER[] = {WII_PICA_TEX_L4, WII_PICA_TEX_LA4, WII_PICA_TEX_L8, WII_PICA_TEX_LA8, WII_PICA_TEX_RGB565,
                                 WII_PICA_TEX_RGBA5551, WII_PICA_TEX_RGBA4, WII_PICA_TEX_RGB8, WII_PICA_TEX_RGBA8};
enum { NORDER = sizeof ORDER / sizeof ORDER[0] };
static const char* name(unsigned f)
{
    switch (f) {
    case WII_PICA_TEX_L4: return "l4"; case WII_PICA_TEX_LA4: return "la4"; case WII_PICA_TEX_L8: return "l8";
    case WII_PICA_TEX_LA8: return "la8"; case WII_PICA_TEX_RGB565: return "rgb565"; case WII_PICA_TEX_RGBA5551: return "rgba5551";
    case WII_PICA_TEX_RGBA4: return "rgba4"; case WII_PICA_TEX_RGB8: return "rgb8"; default: return "rgba8";
    }
}

static unsigned x4(unsigned n) { return n * 17; }
static unsigned x5(unsigned n) { return n << 3 | n >> 2; }
static unsigned x6(unsigned n) { return n << 2 | n >> 4; }

/* a random texel exactly representable in format f; no_a0: alpha never 0 (tex3ds) */
static void gen_texel(unsigned f, int no_a0, uint8_t p[4])
{
    unsigned l;
    switch (f) {
    case WII_PICA_TEX_L4:       l = x4(rnd(16)); p[0] = p[1] = p[2] = (uint8_t)l; p[3] = 255; break;
    case WII_PICA_TEX_LA4:      l = x4(rnd(16)); p[0] = p[1] = p[2] = (uint8_t)l; p[3] = (uint8_t)x4(no_a0 ? 1 + rnd(15) : rnd(16)); break;
    case WII_PICA_TEX_L8:       l = rnd(256); p[0] = p[1] = p[2] = (uint8_t)l; p[3] = 255; break;
    case WII_PICA_TEX_LA8:      l = rnd(256); p[0] = p[1] = p[2] = (uint8_t)l; p[3] = (uint8_t)(no_a0 ? 1 + rnd(255) : rnd(256)); break;
    case WII_PICA_TEX_RGB565:   p[0] = (uint8_t)x5(rnd(32)); p[1] = (uint8_t)x6(rnd(64)); p[2] = (uint8_t)x5(rnd(32)); p[3] = 255; break;
    case WII_PICA_TEX_RGBA5551: p[0] = (uint8_t)x5(rnd(32)); p[1] = (uint8_t)x5(rnd(32)); p[2] = (uint8_t)x5(rnd(32));
                                p[3] = no_a0 || rnd(2) ? 255 : 0; break;
    case WII_PICA_TEX_RGBA4:    p[0] = (uint8_t)x4(rnd(16)); p[1] = (uint8_t)x4(rnd(16)); p[2] = (uint8_t)x4(rnd(16));
                                p[3] = (uint8_t)x4(no_a0 ? 1 + rnd(15) : rnd(16)); break;
    case WII_PICA_TEX_RGB8:     p[0] = (uint8_t)rnd(256); p[1] = (uint8_t)rnd(256); p[2] = (uint8_t)rnd(256); p[3] = 255; break;
    default:                    p[0] = (uint8_t)rnd(256); p[1] = (uint8_t)rnd(256); p[2] = (uint8_t)rnd(256);
                                p[3] = (uint8_t)(no_a0 ? 1 + rnd(255) : rnd(256)); break;
    }
}

static unsigned pot(unsigned v) { unsigned p = 8; while (p < v) p <<= 1; return p; }

/* tile lin (iw x ih) in format f into a w x h texture; 1 if every texel, padding included, reads back exactly */
static int exact_in(const uint8_t* lin, unsigned iw, unsigned ih, unsigned f)
{
    const unsigned w = pot(iw), h = pot(ih);
    const size_t n = wii_gx_pica_bytes(f, w, h);
    uint8_t* buf = malloc(n + 16);
    memset(buf, 0xA5, n + 16);                   /* guard bytes after the data */
    wii_gx_tile(lin, iw, ih, buf, w, h, f);
    for (int k = 0; k < 16; k++) if (buf[n + k] != 0xA5) { CHECK(0, "%s %ux%u: wii_gx_tile wrote past %zu bytes", name(f), w, h, n); break; }
    WiiGxTex t; memset(&t, 0, sizeof t);
    t.w = w; t.h = h; t.iw = iw; t.ih = ih; t.data = buf; t.fmt = (uint8_t)f;
    int ok = 1;
    for (unsigned y = 0; y < h && ok; y++)
    for (unsigned x = 0; x < w; x++) {
        const uint8_t* want = lin + ((size_t)(y < ih ? y : ih - 1) * iw + (x < iw ? x : iw - 1)) * 4;
        uint8_t got[4];
        wii_gx_texel(&t, x, y, got);
        if (memcmp(got, want, 4)) { ok = 0; break; }
    }
    free(buf);
    return ok;
}

/* ------------------------------------------------------------------ PNG writer (stored deflate) for tex3ds */
static uint32_t crc_tab[256];
static uint32_t crc32_of(const uint8_t* p, size_t n, uint32_t c)
{
    if (!crc_tab[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t v = i; for (int k = 0; k < 8; k++) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1; crc_tab[i] = v; }
    c = ~c;
    for (size_t i = 0; i < n; i++) c = crc_tab[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}
static void put32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void chunk(FILE* f, const char* type, const uint8_t* d, size_t n)
{
    uint8_t h[8]; put32(h, (uint32_t)n); memcpy(h + 4, type, 4);
    fwrite(h, 1, 8, f); if (n) fwrite(d, 1, n, f);
    uint32_t c = crc32_of((const uint8_t*)type, 4, 0); c = crc32_of(d, n, c);
    uint8_t t[4]; put32(t, c); fwrite(t, 1, 4, f);
}
static int write_png(const char* path, const uint8_t* rgba, unsigned w, unsigned h)   /* rows top-down */
{
    const size_t raw_n = (size_t)h * (1 + w * 4);
    uint8_t* raw = malloc(raw_n);
    for (unsigned y = 0; y < h; y++) { raw[y * (1 + w * 4)] = 0; memcpy(raw + y * (1 + w * 4) + 1, rgba + (size_t)y * w * 4, w * 4); }
    const size_t nblk = (raw_n + 65534) / 65535;
    uint8_t* z = malloc(2 + raw_n + nblk * 5 + 4);
    size_t o = 0; z[o++] = 0x78; z[o++] = 0x01;
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < raw_n; i++) { a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
    for (size_t pos = 0; pos < raw_n; ) {
        const size_t len = raw_n - pos > 65535 ? 65535 : raw_n - pos;
        z[o++] = pos + len == raw_n; z[o++] = (uint8_t)len; z[o++] = (uint8_t)(len >> 8); z[o++] = (uint8_t)~len; z[o++] = (uint8_t)(~len >> 8);
        memcpy(z + o, raw + pos, len); o += len; pos += len;
    }
    put32(z + o, b << 16 | a); o += 4;
    FILE* f = fopen(path, "wb");
    if (!f) { free(raw); free(z); return 0; }
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    fwrite(sig, 1, 8, f);
    uint8_t ih[13]; put32(ih, w); put32(ih + 4, h); ih[8] = 8; ih[9] = 6; ih[10] = ih[11] = ih[12] = 0;
    chunk(f, "IHDR", ih, 13); chunk(f, "IDAT", z, o); chunk(f, "IEND", NULL, 0);
    fclose(f); free(raw); free(z);
    return 1;
}

static void test_tex3ds(const char* tmpdir)
{
    char t3x[1024];
    const char* dkp = getenv("DEVKITPRO"), *home = getenv("HOME");
    snprintf(t3x, sizeof t3x, "%s/tools/bin/tex3ds", dkp && *dkp ? dkp : "");
    FILE* probe = fopen(t3x, "rb");
    if (!probe && home) { snprintf(t3x, sizeof t3x, "%s/devkitpro/tools/bin/tex3ds", home); probe = fopen(t3x, "rb"); }
    if (!probe) { printf("tex3ds comparison SKIPPED: tex3ds not found (DEVKITPRO or ~/devkitpro)\n"); return; }
    fclose(probe);
    static const unsigned sizes[][2] = {{8, 8}, {16, 16}, {32, 8}, {8, 64}, {64, 32}};
    int compared = 0;
    for (unsigned fi = 0; fi < NORDER; fi++)
    for (unsigned si = 0; si < sizeof sizes / sizeof sizes[0]; si++) {
        const unsigned f = ORDER[fi], w = sizes[si][0], h = sizes[si][1];
        uint8_t* img = malloc((size_t)w * h * 4), *flip = malloc((size_t)w * h * 4);
        for (size_t i = 0; i < (size_t)w * h; i++) gen_texel(f, 1, img + i * 4);
        for (unsigned y = 0; y < h; y++) memcpy(flip + (size_t)y * w * 4, img + (size_t)(h - 1 - y) * w * 4, w * 4);
        char png[1100], out[1100], cmd[3400];
        snprintf(png, sizeof png, "%s/t3x_in.png", tmpdir); snprintf(out, sizeof out, "%s/t3x_out.bin", tmpdir);
        remove(out);
        if (!write_png(png, flip, w, h)) { CHECK(0, "cannot write %s", png); free(img); free(flip); return; }
        snprintf(cmd, sizeof cmd, "'%s' -r -f %s -o '%s' '%s' > /dev/null 2>&1", t3x, name(f), out, png);
        const int rc = system(cmd);
        const size_t n = wii_gx_pica_bytes(f, w, h);
        uint8_t* ref = malloc(n + 64), *ours = calloc(1, n);
        FILE* fo = fopen(out, "rb");
        const size_t got = fo ? fread(ref, 1, n + 64, fo) : 0;
        if (fo) fclose(fo);
        wii_gx_tile(img, w, h, ours, w, h, f);
        /* tex3ds -r: a 4-byte header (compression type 0 = none, 24-bit little-endian size), then the data */
        const int hdr_ok = got == n + 4 && ref[0] == 0 && (size_t)(ref[1] | ref[2] << 8 | ref[3] << 16) == n;
        CHECK(rc == 0 && hdr_ok && !memcmp(ref + 4, ours, n), "%s %ux%u: tex3ds (rc %d, %zu bytes, header %s) and wii_gx_tile differ",
              name(f), w, h, rc, got, hdr_ok ? "ok" : "unexpected");
        compared++;
        free(img); free(flip); free(ref); free(ours);
    }
    printf("tex3ds comparison: %d images, %u formats\n", compared, (unsigned)NORDER);
}

/* ---- 3. smaller levels */
static double step_of(unsigned f, int c)             /* the largest gap between two values of channel c in format f */
{
    switch (f) {
    case WII_PICA_TEX_L4: return c == 3 ? 1 : 17;
    case WII_PICA_TEX_LA4: case WII_PICA_TEX_RGBA4: return 17;
    case WII_PICA_TEX_RGB565: return c == 3 ? 1 : c == 1 ? 5 : 9;
    case WII_PICA_TEX_RGBA5551: return c == 3 ? 255 : 9;
    default: return 1;
    }
}
/* the levels behind t against the image lin (iw x ih) it was made from: texels that differ by more than rounding */
static unsigned bad_levels(const WiiGxTex* t, const uint8_t* lin, double* worst)
{
    const unsigned iw = t->iw, ih = t->ih;
    unsigned bad = 0;
    const uint8_t* d = t->data;
    for (unsigned k = 1; k <= t->levels; k++) {
        d += wii_gx_pica_bytes(t->fmt, t->w >> (k - 1), t->h >> (k - 1));
        WiiGxTex l = *t; l.w = t->w >> k; l.h = t->h >> k; l.data = (uint8_t*)(uintptr_t)d;
        const unsigned nw = k == 1 ? (iw + 1) / 2 : ((iw + 1) / 2 + 1) / 2, nh = k == 1 ? (ih + 1) / 2 : ((ih + 1) / 2 + 1) / 2;
        for (unsigned y = 0; y < l.h; y++)
        for (unsigned x = 0; x < l.w; x++) {
            const unsigned lx = x < nw ? x : nw - 1, ly = y < nh ? y : nh - 1;
            double m[4] = {0, 0, 0, 0};
            if (k == 1) for (unsigned j = 0; j < 4; j++) {
                const unsigned sx = lx * 2 + (j & 1), sy = ly * 2 + (j >> 1);
                for (int c = 0; c < 4; c++) m[c] += lin[((size_t)(sy < ih ? sy : ih - 1) * iw + (sx < iw ? sx : iw - 1)) * 4 + (size_t)c] / 4.0;
            } else for (unsigned j = 0; j < 4; j++) {         /* the mean of four means, an edge one repeated */
                unsigned ax = lx * 2 + (j & 1), ay = ly * 2 + (j >> 1);
                ax = ax < (iw + 1) / 2 ? ax : (iw + 1) / 2 - 1; ay = ay < (ih + 1) / 2 ? ay : (ih + 1) / 2 - 1;
                for (unsigned i = 0; i < 4; i++) {
                    const unsigned sx = ax * 2 + (i & 1), sy = ay * 2 + (i >> 1);
                    for (int c = 0; c < 4; c++) m[c] += lin[((size_t)(sy < ih ? sy : ih - 1) * iw + (sx < iw ? sx : iw - 1)) * 4 + (size_t)c] / 16.0;
                }
            }
            uint8_t got[4];
            wii_gx_texel(&l, x, y, got);
            for (int c = 0; c < 4; c++) {
                /* every level is rounded to 8 bits once more than the one before, then to the format's steps */
                const double st = step_of(t->fmt, c), e = got[c] > m[c] ? got[c] - m[c] : m[c] - got[c], lim = (st > 1 ? st / 2 : 0) + 0.5 * k + 0.01;
                if (e > lim) bad++;
                if (e - lim > *worst) *worst = e - lim;
            }
        }
    }
    return bad;
}
static void test_levels(void)
{
    static const struct { unsigned w, h, n; } want[] = { {8, 8, 0}, {16, 8, 0}, {8, 1024, 0}, {16, 16, 1}, {1024, 16, 1}, {16, 32, 1}, {32, 32, 2}, {64, 32, 2}, {1024, 1024, 2} };
    for (unsigned i = 0; i < sizeof want / sizeof want[0]; i++) CHECK(wii_gx_mip_levels(want[i].w, want[i].h) == want[i].n, "levels of %ux%u", want[i].w, want[i].h);
    wii_gx_opt_mips = 1; CHECK(wii_gx_mip_levels(64, 64) == 1, "wii_gx_opt_mips 1"); wii_gx_opt_mips = 0; CHECK(wii_gx_mip_levels(64, 64) == 0, "wii_gx_opt_mips 0");
    wii_gx_opt_mips = 99; CHECK(wii_gx_mip_levels(1024, 1024) == WII_GX_MIPS, "never more than WII_GX_MIPS"); wii_gx_opt_mips = WII_GX_MIPS;
    for (unsigned k = 0; k < NORDER; k++) for (unsigned w = 8; w <= 1024; w *= 2) for (unsigned hh = 8; hh <= 1024; hh *= 2) {
        const unsigned n = wii_gx_mip_levels(w, hh); const size_t s = wii_gx_pica_bytes(ORDER[k], w, hh);
        CHECK(wii_gx_mip_bytes(ORDER[k], w, hh, n) == (s - (s >> (2 * (n + 1)))) * 4 / 3, "%s %ux%u: bytes of %u levels", name(ORDER[k]), w, hh, n);
    }
    unsigned long texels = 0; int by[3] = {0, 0, 0};
    for (int it = 0; it < 1500; it++) {
        const unsigned f = ORDER[it % NORDER], big = rnd(10) == 0;
        const unsigned iw = 9 + rnd(big ? 200 : 56), ih = 9 + rnd(big ? 200 : 56), w = pot(iw), hh = pot(ih), n = wii_gx_mip_levels(w, hh);
        const size_t bytes = wii_gx_mip_bytes(f, w, hh, n);
        uint8_t* lin = malloc((size_t)iw * ih * 4), *keep = malloc((size_t)iw * ih * 4), *buf = malloc(bytes + 32);
        const int flat = rnd(3) == 0;            /* large areas of one colour, as in the game's textures: a mean there is exact */
        for (size_t i = 0; i < (size_t)iw * ih; i++) { if (flat && i && rnd(20)) memcpy(lin + i * 4, lin + i * 4 - 4, 4); else gen_texel(f, 0, lin + i * 4); }
        memcpy(keep, lin, (size_t)iw * ih * 4);
        memset(buf, 0xA5, bytes + 32);
        wii_gx_tile(lin, iw, ih, buf + 16, w, hh, f);
        const size_t s = wii_gx_pica_bytes(f, w, hh);
        uint8_t* base = malloc(s); memcpy(base, buf + 16, s);
        wii_gx_tile_mips(lin, iw, ih, buf + 16, w, hh, f, n);
        int guard = memcmp(base, buf + 16, s) == 0;
        for (int k = 0; k < 16; k++) guard &= buf[k] == 0xA5 && buf[16 + bytes + (size_t)k] == 0xA5;
        CHECK(guard, "%s %ux%u: written outside the smaller levels", name(f), iw, ih);
        WiiGxTex t; memset(&t, 0, sizeof t);
        t.w = w; t.h = hh; t.iw = iw; t.ih = ih; t.fmt = (uint8_t)f; t.levels = (uint8_t)n; t.data = buf + 16;
        double worst = 0; const unsigned bad = bad_levels(&t, keep, &worst);
        CHECK(!bad, "%s %ux%u: %u values of the smaller levels are not the mean (%.2f beyond the rounding)", name(f), iw, ih, bad, worst);
        if (n && it % 50 == 0) {                 /* the check itself: one wrong texel must be seen */
            memcpy(lin, keep, (size_t)iw * ih * 4); uint8_t* c = lin + 4 * (size_t)rnd(iw * ih); c[0] = c[1] = c[2] = c[0] < 128 ? 255 : 0; worst = 0;
            uint32_t* p = (uint32_t*)(void*)(buf + 16 + s); p[0] ^= 0xFFFFFFFFu;
            CHECK(bad_levels(&t, keep, &worst) > 0, "a wrong texel was not seen"); p[0] ^= 0xFFFFFFFFu;
        }
        for (unsigned k = 1; k <= n; k++) texels += (unsigned long)(w >> k) * (hh >> k);
        by[n]++;
        free(lin); free(keep); free(buf); free(base);
    }
    CHECK(by[1] > 30 && by[2] > 300, "sizes: %d with one level, %d with two", by[1], by[2]);
    printf("smaller levels: %d images with one, %d with two, %lu texels compared\n", by[1], by[2], texels);
}
static void test_levels_tex3ds(const char* tmpdir)
{
    char t3x[1024];
    const char* dkp = getenv("DEVKITPRO"), *home = getenv("HOME");
    snprintf(t3x, sizeof t3x, "%s/tools/bin/tex3ds", dkp && *dkp ? dkp : "");
    FILE* probe = fopen(t3x, "rb");
    if (!probe && home) { snprintf(t3x, sizeof t3x, "%s/devkitpro/tools/bin/tex3ds", home); probe = fopen(t3x, "rb"); }
    if (!probe) return;
    fclose(probe);
    static const unsigned sizes[][2] = {{16, 16}, {32, 32}, {64, 16}, {16, 64}, {64, 32}, {64, 64}};
    int compared = 0;
    for (unsigned fi = 0; fi < NORDER; fi++)
    for (unsigned si = 0; si < sizeof sizes / sizeof sizes[0]; si++) {
        const unsigned f = ORDER[fi], w = sizes[si][0], hh = sizes[si][1], n = wii_gx_mip_levels(w, hh);
        uint8_t* img = malloc((size_t)w * hh * 4), *flip = malloc((size_t)w * hh * 4);
        /* 4x4 texels of one colour: the mean is exact on both levels, no rounding between the two programs */
        for (unsigned y = 0; y < hh; y++) for (unsigned x = 0; x < w; x++) { uint8_t* p = img + ((size_t)y * w + x) * 4; if (!(x & 3) && !(y & 3)) gen_texel(f, 1, p); else memcpy(p, img + ((size_t)(y & ~3u) * w + (x & ~3u)) * 4, 4); }
        for (unsigned y = 0; y < hh; y++) memcpy(flip + (size_t)y * w * 4, img + (size_t)(hh - 1 - y) * w * 4, w * 4);
        char png[1100], out[1100], cmd[3400];
        snprintf(png, sizeof png, "%s/t3x_mip.png", tmpdir); snprintf(out, sizeof out, "%s/t3x_mip.bin", tmpdir);
        remove(out);
        if (!write_png(png, flip, w, hh)) { CHECK(0, "cannot write %s", png); free(img); free(flip); return; }
        snprintf(cmd, sizeof cmd, "'%s' -r -z none -m box -f %s -o '%s' '%s' > /dev/null 2>&1", t3x, name(f), out, png);
        const int rc = system(cmd);
        const size_t bytes = wii_gx_mip_bytes(f, w, hh, n);
        uint8_t* ref = calloc(1, 4 * bytes + 64), *ours = calloc(1, bytes);
        FILE* fo = fopen(out, "rb");
        const size_t got = fo ? fread(ref, 1, 4 * bytes + 64, fo) : 0;
        if (fo) fclose(fo);
        wii_gx_tile(img, w, hh, ours, w, hh, f); wii_gx_tile_mips(img, w, hh, ours, w, hh, f, n);
        CHECK(rc == 0 && got >= bytes + 4 && !memcmp(ref + 4, ours, bytes), "%s %ux%u: tex3ds -m box (rc %d, %zu bytes) and wii_gx_tile_mips (%zu bytes) differ", name(f), w, hh, rc, got, bytes);
        compared++;
        free(img); free(flip); free(ref); free(ours);
    }
    printf("tex3ds -m box comparison: %d images\n", compared);
}

/* ---- 4. through the decoder: a stream that sets up textures and draws */
#define RAM (1u << 20)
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
typedef struct { size_t n; unsigned levels; uint8_t* d; } Store;
static int s_kind[2][2][4][2];
static struct { const WiiGxTex* t; unsigned w, h, levels; } s_was[512]; static int s_nwas, s_late;     /* textures without levels that got them */
static int s_unseamed, s_with, s_flat, s_plain, s_mips, s_seen, s_seen_levels, s_live;
static size_t s_bytes;
static void* st_new(size_t n, unsigned levels, uint8_t** d) { Store* t = calloc(1, sizeof *t); s_bytes += n; t->n = n; t->levels = levels; *d = t->d = malloc(n + 16); memset(t->d, 0xA5, n + 16); s_live++; return t; }
static void* st_alloc(void* u, unsigned w, unsigned hh, unsigned f, uint8_t** d) { (void)u; s_plain++; return st_new(wii_gx_pica_bytes(f, w, hh), 0, d); }
static void* st_alloc_mips(void* u, unsigned w, unsigned hh, unsigned f, unsigned levels, uint8_t** d) { (void)u; s_mips++; CHECK(levels > 0, "tex_alloc_mips without levels"); return st_new(wii_gx_mip_bytes(f, w, hh, levels), levels, d); }
static void st_free(void* u, void* p) { (void)u; if (p) { Store* t = p; for (int k = 0; k < 16; k++) CHECK(t->d[t->n + (size_t)k] == 0xA5, "written behind a texture"); s_bytes -= t->n; free(t->d); free(t); s_live--; } }
static void st_draw(void* u, const WiiPicaState* s, const WiiPicaVtx* v, unsigned nv, const uint16_t* idx, unsigned ni)
{
    (void)u; (void)v; (void)nv; (void)idx; (void)ni;
    if (!s->ntex || !s->tex[0].tex || !s->tex[0].tex->data) return;
    const WiiGxTex* t = s->tex[0].tex;
    const Store* o = t->handle;
    if (!o) return;                              /* the decoder's own white texture */
    const unsigned full = s_with ? wii_gx_mip_levels(t->w, t->h) : 0;
    /* the state itself, from the registers below: linear, depth test, not a cut-out whose seam shows where it repeats (wii_gx_seams: test_wii_gx_seam.c;
       blended here is not by the texture's alpha) */
    uint8_t* lin = malloc((size_t)t->iw * t->ih * 4);
    for (unsigned y = 0; y < t->ih; y++) for (unsigned x = 0; x < t->iw; x++) wii_gx_texel(t, x, y, lin + ((size_t)y * t->iw + x) * 4);
    const unsigned seam = wii_gx_mip_levels(t->w, t->h) ? wii_gx_seams(lin, t->iw, t->ih) : 0, sm = s->blend_on ? seam >> 2 : seam;
    CHECK(t->seam == seam, "%ux%u: seams %X, not %X", t->iw, t->ih, t->seam, seam);
    const int shows = (s->tex[0].wrap_s == PICA_WRAP_REPEAT && (sm & 1)) || (s->tex[0].wrap_t == PICA_WRAP_REPEAT && (sm & 2));
    const int scene = s->tex[0].linear && s->ztest_on && (!shows || (!s->blend_on && !s->atest_on));
    s_unseamed += scene && (s->blend_on || s->atest_on) && (s->tex[0].wrap_s == PICA_WRAP_REPEAT || s->tex[0].wrap_t == PICA_WRAP_REPEAT);
    CHECK(s->tex[0].small == scene, "small %d, scene %d", s->tex[0].small, scene);
    s_kind[s->tex[0].linear][s->ztest_on][s->blend_on | s->atest_on << 1][s->tex[0].wrap_s != PICA_WRAP_CLAMP || s->tex[0].wrap_t != PICA_WRAP_CLAMP]++;
    CHECK(o->levels == t->levels && (t->levels == full || (!scene && !t->levels)), "%ux%u: %u levels, storage for %u, scene %d", t->w, t->h, t->levels, o->levels, scene);
    if (full && !t->levels) s_flat++;            /* only drawn flat (or with the nearest filter) so far */
    int k = 0;
    while (k < s_nwas && (s_was[k].t != t || s_was[k].w != t->w || s_was[k].h != t->h)) k++;
    if (k < s_nwas) s_late += scene && t->levels && !s_was[k].levels; else if (s_nwas < 512) s_nwas++; else k = -1;
    if (k >= 0) { s_was[k].t = t; s_was[k].w = t->w; s_was[k].h = t->h; s_was[k].levels = t->levels; }
    double worst = 0; const unsigned bad = bad_levels(t, lin, &worst);
    CHECK(!bad, "decoded %ux%u %s: %u values of the smaller levels are not the mean", t->iw, t->ih, name(t->fmt), bad);
    free(lin); s_seen++; s_seen_levels += t->levels;
}
static void st_copy(void* u, const WiiGxCopy* c, int drawn) { (void)u; (void)c; (void)drawn; }
static int st_begin(void* u) { (void)u; return 1; }
static void test_decoder(int with)
{
    WiiGxBackend be; memset(&be, 0, sizeof be);
    be.frame_begin = st_begin; be.draw = st_draw; be.copy = st_copy; be.tex_alloc = st_alloc; be.tex_free = st_free; if (with) be.tex_alloc_mips = st_alloc_mips;
    s_unseamed = s_plain = s_mips = s_seen = s_seen_levels = s_flat = s_nwas = s_late = 0; s_with = with;
    wii_gx_opt_skip = 0;                         /* draws nobody can see (alpha test, vertex alpha 0) decode their textures too */
    for (unsigned i = 0; i < RAM; i++) ram[i] = i >= 0x60000 && i < 0x80000 ? 0x77 : (uint8_t)rnd(256);      /* the last of the four: no seams */
    wii_gx_init(&be, ram_fn, 256u << 10);        /* a small budget: textures are thrown out and come back */
    uint64_t before = 0;
    for (int f = 0; f < 100; f++) {              /* the last 40: one frame again and again, nothing changes */
        if (f > 60) { wii_gx_run(S, sn); if (f == 61) before = wii_gx_stats()->tex_decoded; continue; }
        sn = 0;
        if (f == 60) { wii_gx_shutdown(); wii_gx_init(&be, ram_fn, 16u << 20); before = 0; }       /* all of it fits: none may be made twice */
        cp(0x50, 1u << 9 | 1u << 13); cp(0x60, 1); cp(0x70, 1u | 4u << 1 | 1u << 13 | 5u << 14 | 1u << 21 | 4u << 22); cp(0x80, 0x80000000u); cp(0x90, 0);
        const float id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, vp[6] = {320, -228, 16777215, 662, 570, 16777215}, pr[6] = {1, 0, 1, 0, -1, 0};
        xf(0, id, 12); xf(0x101A, vp, 6); xf(0x1020, pr, 6); xf1(0x1026, 1); xf1(0x1009, 1); xf1(0x103F, 1); xf1(0x1040, 0x5u << 7); xf1(0x1018, 0x3Cu << 6 | 0x3C); xf1(0x1050, 0x3D);
        xf(0xF0, id, 12);
        bp(0x00, 1 | 1 << 4); bp(0x28, 0 | 0 << 3 | 1 << 6 | 0 << 7); bp(0xC0, 0x08F0F8); bp(0xC1, 0x08FFA0); bp(0xF6, 0x4); bp(0xF7, 0xE);
        bp(0x20, 342 << 12 | 342); bp(0x21, (342 + 639) << 12 | (342 + 455)); bp(0x59, 342 >> 1 << 10 | 342 >> 1);
        bp(0x43, 0); bp(0x40, 0x17); bp(0x41, 0x18); bp(0x4F, 0); bp(0x50, 0); bp(0x51, 0xFFFFFF);
        for (int k = 0; k < 12; k++) {
            static const uint8_t fmts[] = {0, 1, 2, 3, 4, 5, 6, 14};
            static const uint8_t dim[] = {4, 8, 12, 16, 24, 32, 48, 64, 100, 128};
            const unsigned again = rnd(2), few = rnd(6);          /* one of a few textures: flat in one draw, in the scene in another */
            const unsigned fmt = fmts[again ? few : rnd(8)], w = dim[again ? 5 + few % 4 : rnd(10)], hh = dim[again ? 9 - few % 5 : rnd(10)];
            if (rnd(3) == 0) ram[0x20000 * rnd(4) + rnd(4096)] ^= 0x55;            /* the game changes it: decoded again in place */
            bp(0x40, rnd(3) ? 0x17 : 0x06); bp(0x80, (rnd(3) ? 1 << 4 : 0) | (rnd(2) ? rnd(3) | rnd(3) << 2 : 0));
            bp(0x41, 0x18 | (rnd(3) == 0)); bp(0xF3, rnd(3) ? 0x3F0000 : 0x80 | 6 << 16 | 7 << 19); bp(0x88, (w - 1) | (hh - 1) << 10 | fmt << 20); bp(0x94, (0x20000 * (again ? few & 3 : rnd(4))) >> 5);
            w8(0x80); w16(4); for (int i = 0; i < 4; i++) { wf((float)i / 4); wf((float)(i & 1)); wf(0); w32(0xFFFFFFFF); wf((float)(i & 1)); wf((float)(i >> 1)); }
        }
        bp(0x49, 0); bp(0x4A, 639 | 455 << 10); bp(0x52, 1u << 14 | 1u << 11);
        wii_gx_run(S, sn);
        CHECK(wii_gx_stats()->tex_held + 8 * 8 * 4 == s_bytes, "frame %d: %llu bytes booked, %zu held (256 of them the white texture)", f, (unsigned long long)wii_gx_stats()->tex_held, s_bytes);
    }
    CHECK(wii_gx_stats()->tex_decoded == before, "nothing changed, but %llu textures were decoded again", (unsigned long long)(wii_gx_stats()->tex_decoded - before));
    CHECK(!with || s_flat > 40, "only %d draws with a texture the scene has not used", s_flat);
    CHECK(s_unseamed > 5, "only %d cut-outs that repeat without a seam", s_unseamed);
    CHECK(!with || s_late > 8, "only %d textures got their levels after a flat draw", s_late);
    const uint64_t n = wii_gx_stats()->tex_mips, budget = 256u << 10;
    CHECK(with ? s_mips > 40 && s_seen_levels > 200 && n > 0 : !s_mips && !s_seen_levels && !n, "with %d: %d textures with levels, %d levels seen, %llu counted", with, s_mips, s_seen_levels, (unsigned long long)n);
    CHECK(s_seen > 300 && s_plain > 20, "decoder: %d draws seen, %d textures without levels", s_seen, s_plain);
    for (int i = 0; i < 32; i++) CHECK(s_kind[i >> 4 & 1][i >> 3 & 1][i >> 1 & 3][i & 1] > 0, "kind of draw %d never drawn", i);
    printf("decoder, levels %s: %d draws checked, storage made %d times with, %d without levels (budget %llu KB), %d got them after a flat draw\n", with ? "on" : "off", s_seen, s_mips, s_plain, (unsigned long long)budget >> 10, s_late);
    wii_gx_shutdown();
    CHECK(s_live == 0, "%d textures never freed", s_live);
}

int main(int argc, char** argv)
{
    const char* tmpdir = argc > 1 ? argv[1] : "/tmp";
    int by_choice[16] = {0}, images = 0;
    /* 1. exactness and choice */
    for (int it = 0; it < 4000; it++) {
        const unsigned base = ORDER[rnd(NORDER)];
        const unsigned iw = 1 + rnd(it < 200 ? 4 : 40), ih = 1 + rnd(it < 200 ? 4 : 40);   /* small: padding-heavy */
        const size_t n = (size_t)iw * ih;
        uint8_t* lin = malloc(n * 4);
        for (size_t i = 0; i < n; i++) gen_texel(base, 0, lin + i * 4);
        const int nperturb = rnd(3) ? 0 : 1 + (int)rnd(3);   /* one image in three: a few texels moved by +-1 */
        for (int k = 0; k < nperturb; k++) {
            uint8_t* c = lin + rnd((unsigned)n) * 4 + rnd(4);
            *c = (uint8_t)(*c == 255 ? 254 : *c == 0 ? 1 : *c + (rnd(2) ? 1 : -1));
        }
        if (rnd(8) == 0) for (size_t i = 0; i < n; i++) lin[i * 4 + 3] = rnd(2) ? 0 : 255;   /* binary alpha */
        if (rnd(10) == 0)                        /* every channel 0 or 255: exact in several formats of one size
                                                    (RGBA5551 and RGBA4 both): the order decides */
            for (size_t i = 0; i < n * 4; i++) lin[i] = rnd(2) ? 0 : 255;
        unsigned want = WII_PICA_TEX_RGBA8;
        for (unsigned k = 0; k < NORDER; k++) if (exact_in(lin, iw, ih, ORDER[k])) { want = ORDER[k]; break; }
        uint8_t avg[4];
        const unsigned got = wii_gx_pick_format(lin, n, avg);
        CHECK(got == want, "image %d (%ux%u, made %s, %d perturbed): picked %s, first exact is %s", it, iw, ih, name(base),
              nperturb, name(got), name(want));
        CHECK(exact_in(lin, iw, ih, got), "image %d: picked %s does not read back exactly", it, name(got));
        uint64_t s[4] = {0, 0, 0, 0};
        for (size_t i = 0; i < n; i++) for (int k = 0; k < 4; k++) s[k] += lin[i * 4 + k];
        int avg_ok = 1;
        for (int k = 0; k < 4; k++) avg_ok &= avg[k] == (uint8_t)((s[k] + n / 2) / n);
        CHECK(avg_ok, "image %d: mean wrong", it);
        by_choice[got]++; images++;
        free(lin);
    }
    /* RGBA8-only switch */
    {
        uint8_t px[4] = {17, 17, 17, 255};
        wii_gx_opt_small_formats = 0;
        CHECK(wii_gx_pick_format(px, 1, NULL) == WII_PICA_TEX_RGBA8, "wii_gx_opt_small_formats = 0 must give RGBA8");
        wii_gx_opt_small_formats = 1;
        CHECK(wii_gx_pick_format(px, 1, NULL) == WII_PICA_TEX_L4, "a single (17,17,17,255) texel is L4");
    }
    /* sizes */
    CHECK(wii_gx_pica_bytes(WII_PICA_TEX_L4, 8, 8) == 32 && wii_gx_pica_bytes(WII_PICA_TEX_RGB8, 16, 8) == 384 &&
          wii_gx_pica_bytes(WII_PICA_TEX_RGBA8, 1024, 1024) == 4u << 20 && wii_gx_pica_bytes(WII_PICA_TEX_LA4, 8, 8) == 64,
          "wii_gx_pica_bytes");
    printf("choice: %d images:", images);
    for (unsigned k = 0; k < NORDER; k++) printf(" %s %d", name(ORDER[k]), by_choice[ORDER[k]]);
    printf("\n");
    for (unsigned k = 0; k < NORDER; k++) CHECK(by_choice[ORDER[k]] >= 50, "format %s chosen only %d times", name(ORDER[k]), by_choice[ORDER[k]]);
    /* 2. tex3ds */
    test_tex3ds(tmpdir);
    test_levels();
    test_levels_tex3ds(tmpdir);
    test_decoder(1);
    test_decoder(0);
    printf("wii_gx_tex: %d checks passed, %d failed\n", g_ok, g_fail);
    return g_fail ? 1 : 0;
}
