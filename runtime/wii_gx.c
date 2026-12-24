/*
 * wii_gx.c - GX command processor -> PICA-shaped draws. See wii_gx.h. Decoding is a port of gx_render.py (the
 * reference model, from memory of the GX hardware); the GX -> PICA translation is described at wii_gx_tev_map.
 */
#include "wii_gx.h"
#include "wii_xf_chunk.h"
#include "wii_xf_order.h"
#include "wii_efb_map.h"
#include "wii_words.h"
#include "wii_gx_texfast.h"
#include <math.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char* const wii_gx_approx_names[WII_GX_APPROX_COUNT] = {
    "TEV stage form (bias/sub/scale/clamp)", "TEV compare mode", "TEV constants per stage",
    "TEV register lost", "TEV > 6 combiner stages", "TEV swap table", "> 3 textures per draw",
    "EFB copy kept RGBA (no format conv.)", "texture format/RAM (white)", "indirect texturing", "two color channels",
    "two-sided alpha compare", "blend/logic op", "lines/points", "texgen type/source", "array/DL outside RAM",
};

/* ---------------------------------------------------------------- sampled time split (wii_gx.h) */
uint64_t (*wii_gx_clock)(void);
const char* const wii_gx_prof_names[WII_GX_PROF_N] = {"state", "draw setup", "vertices", "indices", "backend draw",
                                                       "textures", "EFB copies", "frame begin"};
static uint64_t g_prof_rng = 0x2545F4914F6CDD1Dull, g_prof_tex_total;
static uint64_t g_prof_read = ~0ull;   /* cost of one clock read (mean of 256 back-to-back pairs), taken off each timed
                                          phase: a draw is ~50 us on the 3DS, a 3DS clock read is an SVC. Host check
                                          (gx_replay --prof): phases then sum to 95-99% of the replay time (the rest
                                          is stream parsing); with the smallest pair instead, 102-107%. */
static void prof_calibrate(void)
{
    uint64_t sum = 0;
    for (int i = 0; i < 256; i++) { const uint64_t a = wii_gx_clock(), b = wii_gx_clock(); sum += b - a; }
    g_prof_read = sum / 256;
}
static int prof_pick(void)
{
    g_prof_rng ^= g_prof_rng << 13; g_prof_rng ^= g_prof_rng >> 7; g_prof_rng ^= g_prof_rng << 17;
    return (g_prof_rng >> 32) % WII_GX_PROF_EVERY == 0;
}

void wii_gx_prof_estimate(const WiiGxStats* now, const WiiGxStats* prev, double out[WII_GX_PROF_N])
{
    const double draws = (double)(now->prof_draws - (prev ? prev->prof_draws : 0));
    const double smp = (double)(now->prof_sampled - (prev ? prev->prof_sampled : 0));
    for (int i = 0; i < WII_GX_PROF_N; i++) {
        const double raw = (double)(now->prof_raw[i] - (prev ? prev->prof_raw[i] : 0));
        out[i] = i <= WII_GX_PROF_BACKEND ? (smp > 0 ? raw * draws / smp : 0.0) : raw;
    }
}

static inline uint32_t bitsu(uint32_t v, unsigned lo, unsigned n) { return (v >> lo) & ((1u << n) - 1u); }
static inline uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
static inline float f32u(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

/* =============================================================== textures */
static const uint8_t BLK[16][3] = {   /* block w, h, bits per texel; 0 = unknown format */
    [0] = {8, 8, 4}, [1] = {8, 4, 8}, [2] = {8, 4, 8}, [3] = {4, 4, 16}, [4] = {4, 4, 16}, [5] = {4, 4, 16},
    [6] = {4, 4, 32}, [8] = {8, 8, 4}, [9] = {8, 4, 8}, [10] = {4, 4, 16}, [14] = {8, 8, 4} };

size_t wii_gx_texture_bytes(unsigned fmt, unsigned w, unsigned h)
{
    if (fmt > 15 || !BLK[fmt][0]) return 0;
    const unsigned bw = BLK[fmt][0], bh = BLK[fmt][1], bpp = BLK[fmt][2];
    return (size_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * bw * bh * bpp / 8;
}

static inline void c565(uint32_t v, uint8_t* o)
{ o[0] = (uint8_t)(((v >> 11) & 31) * 255 / 31); o[1] = (uint8_t)(((v >> 5) & 63) * 255 / 63); o[2] = (uint8_t)((v & 31) * 255 / 31); }
static inline void rgb5a3(uint32_t v, uint8_t* o)
{
    if (v & 0x8000) { o[0] = (uint8_t)(((v >> 10) & 31) * 255 / 31); o[1] = (uint8_t)(((v >> 5) & 31) * 255 / 31);
                      o[2] = (uint8_t)((v & 31) * 255 / 31); o[3] = 255; }
    else { o[0] = (uint8_t)(((v >> 8) & 15) * 17); o[1] = (uint8_t)(((v >> 4) & 15) * 17); o[2] = (uint8_t)((v & 15) * 17);
           o[3] = (uint8_t)(((v >> 12) & 7) * 255 / 7); }
}

void wii_gx_pal_entry(uint16_t v, unsigned fmt, uint8_t o[4])
{
    if (fmt == 0) { o[0] = o[1] = o[2] = (uint8_t)(v & 0xFF); o[3] = (uint8_t)(v >> 8); }
    else if (fmt == 1) { c565(v, o); o[3] = 255; }
    else rgb5a3(v, o);
}

int wii_gx_decode_texture(const uint8_t* src, unsigned fmt, unsigned w, unsigned h, const uint8_t (*pal)[4], uint8_t* out)
{
    if (fmt > 15 || !BLK[fmt][0]) return 0;
    const unsigned bw = BLK[fmt][0], bh = BLK[fmt][1], bpp = BLK[fmt][2];
    const unsigned nbx = (w + bw - 1) / bw, nby = (h + bh - 1) / bh;
    const size_t blk_bytes = (size_t)bw * bh * bpp / 8;
    for (unsigned by = 0; by < nby; by++)
    for (unsigned bx = 0; bx < nbx; bx++) {
        const uint8_t* b = src + ((size_t)by * nbx + bx) * blk_bytes;
        for (unsigned y = 0; y < bh; y++)
        for (unsigned x = 0; x < bw; x++) {
            const unsigned X = bx * bw + x, Y = by * bh + y;
            uint8_t px[4];
            const unsigned i = y * bw + x;
            switch (fmt) {
            case 0: case 8: {
                const unsigned v = (b[i >> 1] >> ((i & 1) ? 0 : 4)) & 15;
                if (fmt == 0) px[0] = px[1] = px[2] = px[3] = (uint8_t)(v * 17);
                else memcpy(px, pal[v], 4);
                break; }
            case 1: px[0] = px[1] = px[2] = px[3] = b[i]; break;
            case 9: memcpy(px, pal[b[i]], 4); break;
            case 2: px[0] = px[1] = px[2] = (uint8_t)((b[i] & 15) * 17); px[3] = (uint8_t)((b[i] >> 4) * 17); break;
            case 3: { const uint16_t v = be16(b + 2 * i); px[0] = px[1] = px[2] = (uint8_t)(v & 0xFF); px[3] = (uint8_t)(v >> 8); break; }
            case 4: c565(be16(b + 2 * i), px); px[3] = 255; break;
            case 5: rgb5a3(be16(b + 2 * i), px); break;
            case 10: memcpy(px, pal[be16(b + 2 * i) & 0x3FFF], 4); break;
            case 6: px[3] = b[2 * i]; px[0] = b[2 * i + 1]; px[1] = b[32 + 2 * i]; px[2] = b[32 + 2 * i + 1]; break;
            case 14: {                                   /* 4 DXT1 sub-blocks of 4x4, 8 bytes each */
                const uint8_t* s = b + ((y >> 2) * 2 + (x >> 2)) * 8;
                const uint32_t c0 = be16(s), c1 = be16(s + 2);
                uint8_t p[4][4];
                c565(c0, p[0]); c565(c1, p[1]);
                for (int k = 0; k < 3; k++) {
                    if (c0 > c1) { p[2][k] = (uint8_t)((2 * p[0][k] + p[1][k]) / 3); p[3][k] = (uint8_t)((p[0][k] + 2 * p[1][k]) / 3); }
                    else { p[2][k] = (uint8_t)((p[0][k] + p[1][k]) / 2); p[3][k] = 0; }
                }
                p[0][3] = p[1][3] = p[2][3] = 255; p[3][3] = c0 > c1 ? 255 : 0;
                const unsigned sel = (s[4 + (y & 3)] >> (6 - 2 * (x & 3))) & 3;
                memcpy(px, p[sel], 4);
                break; }
            default: return 0;
            }
            if (X < w && Y < h) memcpy(out + ((size_t)Y * w + X) * 4, px, 4);
        }
    }
    return 1;
}

static inline unsigned morton8(unsigned x, unsigned y)
{
    static const uint8_t xl[8] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15};
    static const uint8_t yl[8] = {0x00, 0x02, 0x08, 0x0a, 0x20, 0x22, 0x28, 0x2a};
    return xl[x & 7] + yl[y & 7];
}

static inline size_t tiled_index(unsigned x, unsigned y, unsigned w, unsigned h)
{
    const unsigned my = h - 1 - y;                       /* PICA rows go bottom-up (Citra: t = height - 1 - t) */
    return ((size_t)(my >> 3) * (w >> 3) + (x >> 3)) * 64 + morton8(x, my);
}

size_t wii_gx_tiled_offset(unsigned x, unsigned y, unsigned w, unsigned h) { return tiled_index(x, y, w, h) * 4; }

void wii_gx_tile_rgba8(const uint8_t* lin, unsigned iw, unsigned ih, uint8_t* tiled, unsigned w, unsigned h)
{
    for (unsigned y = 0; y < h; y++) {
        const uint8_t* row = lin + (size_t)(y < ih ? y : ih - 1) * iw * 4;
        for (unsigned x = 0; x < w; x++) {
            const uint8_t* p = row + (size_t)(x < iw ? x : iw - 1) * 4;
            uint8_t* d = tiled + wii_gx_tiled_offset(x, y, w, h);
            d[0] = p[3]; d[1] = p[2]; d[2] = p[1]; d[3] = p[0];
        }
    }
}

/* PICA formats other than RGBA8 (byte layouts as devkitPro's tex3ds writes them; test_wii_gx.py compares) */
int wii_gx_opt_small_formats = 1;
static const uint8_t PICA_BITS[WII_PICA_TEX_FORMATS] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8};
unsigned wii_gx_pica_bits(unsigned f) { return f < WII_PICA_TEX_FORMATS ? PICA_BITS[f] : 32; }
size_t wii_gx_pica_bytes(unsigned f, unsigned w, unsigned h) { return (size_t)w * h * wii_gx_pica_bits(f) / 8; }

unsigned wii_gx_pick_format(const uint8_t* lin, size_t n, uint8_t avg[4])
{
    /* each word collects a condition's failures over all texels (0 = every texel fits) */
    unsigned not_opaque = 0, not_grey = 0, bad4_rgb = 0, bad4_a = 0, not_abin = 0, bad5_rb = 0, bad5_g = 0, bad6_g = 0;
    uint64_t sum[4] = {0, 0, 0, 0};
    for (size_t i = 0; i < n; i++) {
        const unsigned r = lin[i * 4], g = lin[i * 4 + 1], b = lin[i * 4 + 2], a = lin[i * 4 + 3];
        sum[0] += r; sum[1] += g; sum[2] += b; sum[3] += a;
        not_opaque |= a ^ 255;
        not_grey |= (r ^ g) | (g ^ b);
        bad4_rgb |= ((r & 15) ^ (r >> 4)) | ((g & 15) ^ (g >> 4)) | ((b & 15) ^ (b >> 4));
        bad4_a |= (a & 15) ^ (a >> 4);
        not_abin |= (a + 1) & 0xFE;              /* 0 for a = 0 and a = 255 only */
        bad5_rb |= ((r & 7) ^ (r >> 5)) | ((b & 7) ^ (b >> 5));
        bad5_g |= (g & 7) ^ (g >> 5);
        bad6_g |= (g & 3) ^ (g >> 6);
    }
    if (avg) for (int k = 0; k < 4; k++) avg[k] = n ? (uint8_t)((sum[k] + n / 2) / n) : 255;
    if (!wii_gx_opt_small_formats) return WII_PICA_TEX_RGBA8;
    if (!not_grey && !bad4_rgb && !not_opaque) return WII_PICA_TEX_L4;
    if (!not_grey && !bad4_rgb && !bad4_a) return WII_PICA_TEX_LA4;
    if (!not_grey && !not_opaque) return WII_PICA_TEX_L8;
    if (!not_grey) return WII_PICA_TEX_LA8;
    if (!not_opaque && !bad5_rb && !bad6_g) return WII_PICA_TEX_RGB565;
    if (!not_abin && !bad5_rb && !bad5_g) return WII_PICA_TEX_RGBA5551;
    if (!bad4_rgb && !bad4_a) return WII_PICA_TEX_RGBA4;
    if (!not_opaque) return WII_PICA_TEX_RGB8;
    return WII_PICA_TEX_RGBA8;
}

void wii_gx_tile(const uint8_t* lin, unsigned iw, unsigned ih, uint8_t* tiled, unsigned w, unsigned h, unsigned fmt)
{
    if (fmt == WII_PICA_TEX_RGBA8) { wii_gx_tile_rgba8(lin, iw, ih, tiled, w, h); return; }
    if (fmt == WII_PICA_TEX_L4) memset(tiled, 0, (size_t)w * h / 2);   /* nibbles are OR-ed in */
    for (unsigned y = 0; y < h; y++) {
        const uint8_t* row = lin + (size_t)(y < ih ? y : ih - 1) * iw * 4;
        for (unsigned x = 0; x < w; x++) {
            const uint8_t* p = row + (size_t)(x < iw ? x : iw - 1) * 4;
            const unsigned r = p[0], g = p[1], b = p[2], a = p[3];
            const size_t i = tiled_index(x, y, w, h);
            unsigned v;
            switch (fmt) {
            case WII_PICA_TEX_RGB8: tiled[i * 3] = (uint8_t)b; tiled[i * 3 + 1] = (uint8_t)g; tiled[i * 3 + 2] = (uint8_t)r; break;
            case WII_PICA_TEX_RGBA5551: v = (r >> 3) << 11 | (g >> 3) << 6 | (b >> 3) << 1 | (a >> 7); goto u16;
            case WII_PICA_TEX_RGB565:   v = (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3); goto u16;
            case WII_PICA_TEX_RGBA4:    v = (r >> 4) << 12 | (g >> 4) << 8 | (b >> 4) << 4 | (a >> 4); goto u16;
            case WII_PICA_TEX_LA8:      tiled[i * 2] = (uint8_t)a; tiled[i * 2 + 1] = (uint8_t)r; break;
            case WII_PICA_TEX_L8:       tiled[i] = (uint8_t)r; break;
            case WII_PICA_TEX_LA4:      tiled[i] = (uint8_t)((r >> 4) << 4 | (a >> 4)); break;
            case WII_PICA_TEX_L4:       tiled[i >> 1] |= (uint8_t)((r >> 4) << ((i & 1) * 4)); break;
            default: break;
            u16: tiled[i * 2] = (uint8_t)v; tiled[i * 2 + 1] = (uint8_t)(v >> 8); break;
            }
        }
    }
}

static inline uint8_t x4(unsigned v) { return (uint8_t)(v * 17); }
static inline uint8_t x5(unsigned v) { return (uint8_t)(v << 3 | v >> 2); }
static inline uint8_t x6(unsigned v) { return (uint8_t)(v << 2 | v >> 4); }

/* ---- smaller levels (wii_gx.h) */
int wii_gx_opt_mips = WII_GX_MIPS;
int wii_gx_opt_copy_two = 1;
unsigned wii_gx_mip_levels(unsigned w, unsigned h)
{
    unsigned n = 0;
    while ((int)n < wii_gx_opt_mips && n < WII_GX_MIPS && w >> (n + 1) >= 8 && h >> (n + 1) >= 8) n++;
    return n;
}
size_t wii_gx_mip_bytes(unsigned f, unsigned w, unsigned h, unsigned levels)
{
    size_t n = 0;
    for (unsigned k = 0; k <= levels; k++) n += wii_gx_pica_bytes(f, w >> k, h >> k);
    return n;
}
static void halve(uint32_t* p, unsigned* iw, unsigned* ih)   /* in place: a texel never lands behind one still to be read */
{
    const unsigned w = *iw, h = *ih, nw = (w + 1) / 2, nh = (h + 1) / 2;
    const uint32_t m = 0x00FF00FFu, half = 0x00020002u;
    uint32_t* d = p;
    for (unsigned y = 0; y < nh; y++) {
        const uint32_t* a = p + (size_t)(2 * y) * w, *b = 2 * y + 1 < h ? a + w : a;
        for (unsigned x = 0; x < nw; x++) {
            const unsigned i = 2 * x, j = i + 1 < w ? i + 1 : i;
            const uint32_t s = a[i], t = a[j], u = b[i], v = b[j];
            const uint32_t e = ((s & m) + (t & m) + (u & m) + (v & m) + half) >> 2 & m;
            const uint32_t o = ((s >> 8 & m) + (t >> 8 & m) + (u >> 8 & m) + (v >> 8 & m) + half) >> 2 & m;
            *d++ = e | o << 8;
        }
    }
    *iw = nw; *ih = nh;
}
int wii_gx_opt_seams = 1;
/* the means of the n x n texels at (x, y); past the end: the last ones */
static void block_mean(const uint8_t* lin, unsigned w, unsigned h, unsigned x, unsigned y, unsigned n, unsigned o[4])
{
    for (int k = 0; k < 4; k++) o[k] = 0;
    for (unsigned j = 0; j < n; j++)
        for (unsigned i = 0; i < n; i++) {
            const uint8_t* p = lin + ((size_t)(y + j < h ? y + j : h - 1) * w + (x + i < w ? x + i : w - 1)) * 4;
            for (int k = 0; k < 4; k++) o[k] += p[k];
        }
    for (int k = 0; k < 4; k++) o[k] /= n * n;
}
unsigned wii_gx_seams(const uint8_t* lin, unsigned w, unsigned h)
{
    const unsigned n = 1u << WII_GX_MIPS;
    unsigned m = 0;
    for (int axis = 0; axis < 2; axis++) {
        const unsigned along = axis ? w : h, last = ((axis ? h : w) - 1) / n * n;
        for (unsigned i = 0; i < along; i += n) {
            unsigned a[4], b[4];
            block_mean(lin, w, h, axis ? i : 0, axis ? 0 : i, n, a); block_mean(lin, w, h, axis ? i : last, axis ? last : i, n, b);
            for (int k = 0; k < 4; k++)
                if ((a[k] > b[k] ? a[k] - b[k] : b[k] - a[k]) > WII_GX_SEAM_TOL) m |= ((k == 3 ? 1u : 0u) | 1u << WII_GX_SEAM_ANY) << axis;
        }
    }
    return m;
}
void wii_gx_tile_mips(uint8_t* lin, unsigned iw, unsigned ih, uint8_t* tiled, unsigned w, unsigned h, unsigned fmt, unsigned levels)
{
    /* bits of R, G, B, A in fmt: wii_gx_tile cuts the rest off, which is right for texels fmt holds; a mean is rounded first */
    static const uint8_t bits[WII_PICA_TEX_FORMATS][4] = {
        [WII_PICA_TEX_RGBA5551] = {5, 5, 5, 1}, [WII_PICA_TEX_RGB565] = {5, 6, 5, 8}, [WII_PICA_TEX_RGBA4] = {4, 4, 4, 4},
        [WII_PICA_TEX_LA4] = {4, 4, 4, 4}, [WII_PICA_TEX_L4] = {4, 4, 4, 8} };
    uint8_t near[4][256];
    const int cut = bits[fmt][0] != 0;
    if (cut) for (int k = 0; k < 4; k++) for (unsigned v = 0; v < 256; v++) {
        const unsigned n = bits[fmt][k], q = (v * ((1u << n) - 1) + 127) / 255;
        near[k][v] = n == 1 ? (uint8_t)(q * 255) : n == 4 ? x4(q) : n == 5 ? x5(q) : n == 6 ? x6(q) : (uint8_t)v;
    }
    uint32_t* const p = (uint32_t*)(void*)lin;
    for (unsigned k = 0; k < levels; k++) {
        tiled += wii_gx_pica_bytes(fmt, w, h);
        halve(p, &iw, &ih);                      /* not rounded: the next level is made from it */
        w >>= 1; h >>= 1;
        const size_t n = (size_t)iw * ih * 4;
        uint8_t* const r = lin + n;              /* free: iw, ih were >= 9, so twice the new size is less than the old one */
        if (cut) for (size_t i = 0; i < n; i += 4) for (int c = 0; c < 4; c++) r[i + c] = near[c][lin[i + c]];
        wii_gx_tile(cut ? r : lin, iw, ih, tiled, w, h, fmt);
    }
}

void wii_gx_texel(const WiiGxTex* t, unsigned x, unsigned y, uint8_t o[4])
{
    const size_t i = tiled_index(x, y, t->w, t->h);
    const uint8_t* d = t->data;
    unsigned v;
    switch (t->fmt) {
    case WII_PICA_TEX_RGB8:     o[0] = d[i * 3 + 2]; o[1] = d[i * 3 + 1]; o[2] = d[i * 3]; o[3] = 255; return;
    case WII_PICA_TEX_RGBA5551: v = d[i * 2] | d[i * 2 + 1] << 8;
                                o[0] = x5(v >> 11); o[1] = x5((v >> 6) & 31); o[2] = x5((v >> 1) & 31); o[3] = (v & 1) ? 255 : 0; return;
    case WII_PICA_TEX_RGB565:   v = d[i * 2] | d[i * 2 + 1] << 8;
                                o[0] = x5(v >> 11); o[1] = x6((v >> 5) & 63); o[2] = x5(v & 31); o[3] = 255; return;
    case WII_PICA_TEX_RGBA4:    v = d[i * 2] | d[i * 2 + 1] << 8;
                                o[0] = x4(v >> 12); o[1] = x4((v >> 8) & 15); o[2] = x4((v >> 4) & 15); o[3] = x4(v & 15); return;
    case WII_PICA_TEX_LA8:      o[0] = o[1] = o[2] = d[i * 2 + 1]; o[3] = d[i * 2]; return;
    case WII_PICA_TEX_L8:       o[0] = o[1] = o[2] = d[i]; o[3] = 255; return;
    case WII_PICA_TEX_LA4:      o[0] = o[1] = o[2] = x4(d[i] >> 4); o[3] = x4(d[i] & 15); return;
    case WII_PICA_TEX_L4:       o[0] = o[1] = o[2] = x4((d[i >> 1] >> ((i & 1) * 4)) & 15); o[3] = 255; return;
    default:                    o[0] = d[i * 4 + 3]; o[1] = d[i * 4 + 2]; o[2] = d[i * 4 + 1]; o[3] = d[i * 4]; return;
    }
}

/* =============================================================== TEV -> PICA combiner */
/* Operand of the translation: a source and a component selection; constants carry their value. */
enum { S_ZERO, S_CONST, S_PREV, S_STAGE /* this GX stage's own intermediate (PICA previous) */, S_TEX, S_PRIM,
       S_BUF /* a TEV register held by the PICA combiner buffer; unit = the register */ };
enum { SEL_RGB, SEL_A, SEL_R, SEL_G, SEL_B };
typedef struct { uint8_t src, sel, unit, cv[3]; } Op;      /* color part: cv = RGB; alpha part: cv[0] */
typedef struct { uint8_t func, n; Op in[3]; uint8_t neg[3]; uint8_t scale; } HalfOp;

static int op_eq(const Op* a, const Op* b)
{
    if (a->src != b->src) return 0;
    if (a->src == S_ZERO) return 1;
    if (a->src == S_CONST) return !memcmp(a->cv, b->cv, 3);
    return a->sel == b->sel && a->unit == b->unit;
}
static Op op_zero(void) { Op o; memset(&o, 0, sizeof o); return o; }
static Op op_const3(uint8_t r, uint8_t g, uint8_t b)      /* a zero constant is S_ZERO (simplifications see it) */
{
    Op o = op_zero();
    if (r | g | b) { o.src = S_CONST; o.cv[0] = r; o.cv[1] = g; o.cv[2] = b; }
    return o;
}
static Op op_src(uint8_t src, uint8_t sel, uint8_t unit) { Op o = op_zero(); o.src = src; o.sel = sel; o.unit = unit; return o; }
static int is_one(const Op* o, int alpha) { return o->src == S_CONST && o->cv[0] == 255 && (alpha || (o->cv[1] == 255 && o->cv[2] == 255)); }
static int reads_prev(const Op* o) { return o->src == S_PREV; }

typedef struct {
    uint64_t* approx;
    int exact;
} MapCtx;
static void approx(MapCtx* m, int what) { m->approx[what]++; m->exact = 0; }

/* The constant of one PICA stage, as 4 channels: a colored constant takes R, G, B together; a gray value (color
 * operand R = G = B, or an alpha operand) takes any one channel and is read back with OPC_R/G/B/ALPHA. */
typedef struct { uint8_t v[4], used[4]; } KSlot;
static int kslot_color(KSlot* k, const uint8_t cv[3], uint8_t* opr);
static int op_is_color_const(const Op* o);
/* Do the constants among these color operands fit one PICA stage constant? Same rule as put_color_op. */
static int consts_fit(const Op* o, int n, const KSlot* pre)
{
    KSlot k; if (pre) k = *pre; else memset(&k, 0, sizeof k);
    uint8_t opr;
    static const uint8_t zero[3] = {0, 0, 0};
    for (int pass = 0; pass < 2; pass++)              /* colors first, then grays: the order put_color_op sees */
        for (int i = 0; i < n; i++)
            if ((o[i].src == S_CONST || o[i].src == S_ZERO) && op_is_color_const(&o[i]) == !pass &&
                !kslot_color(&k, o[i].src == S_CONST ? o[i].cv : zero, &opr)) return 0;
    return 1;
}

/* GX lerp + d + bias, sub, scale -> 1 or 2 PICA half-stages (exact unless counted). */
static int expand(MapCtx* m, Op a, Op b, Op c, Op d, uint32_t env, int alpha, HalfOp* out, const KSlot* pre)
{
    const unsigned bias = (env >> 16) & 3, sub = (env >> 18) & 1, clampf = (env >> 19) & 1, scale = (env >> 20) & 3;
    int n = 0;
    memset(out, 0, 4 * sizeof *out);
    if (bias == 3) {
        /* compare mode: d + (a > b ? c : 0). GREATER is exact for 8-bit values in 4 PICA stages: (a - b) clamps at 0,
         * x4 (stage scale), then (x + x) x4 twice: 256 (a - b) >= 1 for a - b >= 1/255, clamped to exactly 1; then
         * times c plus d. R8 compares the red channel and applies the result to all three (gx_render.py also treats
         * GR16 / BGR24 like R8: counted). EQUAL modes are not done: output d (counted). */
        const unsigned mode = (scale << 1) | sub;
        if (!(mode & 1) && !reads_prev(&c) && !reads_prev(&d)) {
            Op x = a, y = b;
            if (!alpha && mode != 6) {                       /* compare red only */
                if (mode != 0) approx(m, WII_GX_APPROX_TEV_COMPARE);
                Op* p[2] = { &x, &y };
                for (int i = 0; i < 2; i++) {
                    if (p[i]->src == S_CONST) p[i]->cv[1] = p[i]->cv[2] = p[i]->cv[0];
                    else if (p[i]->src != S_ZERO && p[i]->sel == SEL_RGB) p[i]->sel = SEL_R;
                }
            }
            const Op stage = op_src(S_STAGE, alpha ? SEL_A : SEL_RGB, 0);
            if (y.src == S_ZERO) { out[0].func = PICA_REPLACE; out[0].in[0] = x; }
            else { out[0].func = PICA_SUBTRACT; out[0].in[0] = x; out[0].in[1] = y; }
            out[0].scale = 2;
            for (int i = 1; i <= 2; i++) { out[i].func = PICA_ADD; out[i].in[0] = out[i].in[1] = stage; out[i].scale = 2; }
            if (d.src == S_ZERO) { out[3].func = PICA_MODULATE; out[3].in[0] = stage; out[3].in[1] = c; }
            else { out[3].func = PICA_MULTIPLY_ADD; out[3].in[0] = stage; out[3].in[1] = c; out[3].in[2] = d; }
            if (!clampf) approx(m, WII_GX_APPROX_TEV_FORM);
            return 4;
        }
        approx(m, WII_GX_APPROX_TEV_COMPARE);
        out[0].func = PICA_REPLACE; out[0].in[0] = d; return 1;
    }
    /* lerp(a, b, c) = a (1 - c) + b c, simplified */
    enum { L_ZERO, L_ONE, L_MUL, L_LERP } lk;
    Op x = op_zero(), y = op_zero(); int ny = 0;
    if (c.src == S_ZERO || op_eq(&a, &b)) { lk = L_ONE; x = a; }
    else if (is_one(&c, alpha)) { lk = L_ONE; x = b; }
    else if (a.src == S_ZERO) { if (b.src == S_ZERO) lk = L_ZERO; else { lk = L_MUL; x = b; y = c; } }
    else if (b.src == S_ZERO) { lk = L_MUL; x = a; y = c; ny = 1; }
    else lk = L_LERP;
    if (lk == L_ONE && x.src == S_ZERO) lk = L_ZERO;
    const Op stage = op_src(S_STAGE, alpha ? SEL_A : SEL_RGB, 0);
    if (!sub) {
        if (d.src == S_ZERO) {
            if (lk == L_ZERO) { out[0].func = PICA_SUBTRACT; out[0].in[0] = out[0].in[1] = stage; } /* x - x = 0 */
            else if (lk == L_ONE) { out[0].func = PICA_REPLACE; out[0].in[0] = x; }
            else if (lk == L_MUL) { out[0].func = PICA_MODULATE; out[0].in[0] = x; out[0].in[1] = y; out[0].neg[1] = (uint8_t)ny; }
            else if (!alpha && !consts_fit((const Op[3]){a, b, c}, 3, pre) && consts_fit((const Op[2]){b, c}, 2, pre) &&
                     consts_fit((const Op[2]){a, c}, 2, NULL) && !reads_prev(&a) && !reads_prev(&c)) {
                /* two constants a, b: b c, then a (1 - c) + that, one constant per stage (all terms >= 0: exact) */
                out[0].func = PICA_MODULATE; out[0].in[0] = b; out[0].in[1] = c;
                out[1].func = PICA_MULTIPLY_ADD; out[1].in[0] = a; out[1].in[1] = c; out[1].neg[1] = 1; out[1].in[2] = stage;
                n = 2;
                if (bias) approx(m, WII_GX_APPROX_TEV_FORM);
                goto scale_clamp;
            }
            else { out[0].func = PICA_INTERPOLATE; out[0].in[0] = b; out[0].in[1] = a; out[0].in[2] = c; }
            n = 1;
            if (bias == 2 && lk == L_ONE) { out[0].func = PICA_ADD_SIGNED; out[0].in[1] = op_zero(); }   /* x + 0 - 0.5 */
            else if (bias) approx(m, WII_GX_APPROX_TEV_FORM);
        } else {
            if (lk == L_ZERO) { out[0].func = PICA_REPLACE; out[0].in[0] = d; n = 1; }
            else if (lk == L_ONE) { out[0].func = bias == 2 ? PICA_ADD_SIGNED : PICA_ADD; out[0].in[0] = x; out[0].in[1] = d; n = 1; }
            else if (lk == L_MUL) { out[0].func = PICA_MULTIPLY_ADD; out[0].in[0] = x; out[0].in[1] = y; out[0].neg[1] = (uint8_t)ny; out[0].in[2] = d; n = 1; }
            else if (!reads_prev(&a) && !reads_prev(&c)) {    /* b c + d, then a (1 - c) + that */
                out[0].func = PICA_MULTIPLY_ADD; out[0].in[0] = b; out[0].in[1] = c; out[0].in[2] = d;
                out[1].func = PICA_MULTIPLY_ADD; out[1].in[0] = a; out[1].in[1] = c; out[1].neg[1] = 1; out[1].in[2] = stage; n = 2;
            } else if (!reads_prev(&b) && !reads_prev(&c)) {
                out[0].func = PICA_MULTIPLY_ADD; out[0].in[0] = a; out[0].in[1] = c; out[0].neg[1] = 1; out[0].in[2] = d;
                out[1].func = PICA_MULTIPLY_ADD; out[1].in[0] = b; out[1].in[1] = c; out[1].in[2] = stage; n = 2;
            } else {
                approx(m, WII_GX_APPROX_TEV_FORM);            /* d dropped */
                out[0].func = PICA_INTERPOLATE; out[0].in[0] = b; out[0].in[1] = a; out[0].in[2] = c; n = 1;
            }
            if (bias && !(bias == 2 && lk == L_ONE)) approx(m, WII_GX_APPROX_TEV_FORM);
        }
    } else {                                                  /* d - lerp */
        if (bias) approx(m, WII_GX_APPROX_TEV_FORM);
        if (lk == L_ZERO) { out[0].func = PICA_REPLACE; out[0].in[0] = d; n = 1; }
        else if (lk == L_ONE) { out[0].func = PICA_SUBTRACT; out[0].in[0] = d; out[0].in[1] = x; n = 1; }
        else if (!reads_prev(&d)) {
            if (lk == L_MUL) { out[0].func = PICA_MODULATE; out[0].in[0] = x; out[0].in[1] = y; out[0].neg[1] = (uint8_t)ny; }
            else { out[0].func = PICA_INTERPOLATE; out[0].in[0] = b; out[0].in[1] = a; out[0].in[2] = c; }
            out[1].func = PICA_SUBTRACT; out[1].in[0] = d; out[1].in[1] = stage; n = 2;
        } else {
            approx(m, WII_GX_APPROX_TEV_FORM);
            out[0].func = PICA_REPLACE; out[0].in[0] = d; n = 1;
        }
    }
scale_clamp:
    if (scale == 1 || scale == 2) out[n - 1].scale = (uint8_t)scale;
    else if (scale == 3) approx(m, WII_GX_APPROX_TEV_FORM);
    if (!clampf) approx(m, WII_GX_APPROX_TEV_FORM);
    return n;
}

/* A gray value into one channel of the stage constant (an equal one, else a free one, alpha first). Returns the
 * channel (0 R, 1 G, 2 B, 3 A) or -1. */
static int kslot_gray(KSlot* k, uint8_t v)
{
    for (int i = 3; i >= 0; i--) if (k->used[i] && k->v[i] == v) return i;
    for (int i = 3; i >= 0; i--) if (!k->used[i]) { k->used[i] = 1; k->v[i] = v; return i; }
    return -1;
}

/* A color constant into the stage constant (colored: R, G, B; gray: one channel). Returns 0 if it does not fit.
 * Callers place colored constants first. */
static int kslot_color(KSlot* k, const uint8_t cv[3], uint8_t* opr)
{
    static const uint8_t chop[4] = {PICA_OPC_R, PICA_OPC_G, PICA_OPC_B, PICA_OPC_ALPHA};
    if (cv[0] == cv[1] && cv[1] == cv[2]) {
        const int ch = kslot_gray(k, cv[0]);
        if (ch < 0) return 0;
        *opr = chop[ch];
        return 1;
    }
    for (int i = 0; i < 3; i++) if (k->used[i] && k->v[i] != cv[i]) return 0;
    for (int i = 0; i < 3; i++) { k->used[i] = 1; k->v[i] = cv[i]; }
    *opr = PICA_OPC_COLOR;
    return 1;
}

static int op_is_color_const(const Op* o)
{
    return o->src == S_CONST && !(o->cv[0] == o->cv[1] && o->cv[1] == o->cv[2]);
}

static void put_color_op(MapCtx* m, KSlot* k, const Op* o, int neg, uint8_t* src, uint8_t* opr)
{
    static const uint8_t selop[5] = {PICA_OPC_COLOR, PICA_OPC_ALPHA, PICA_OPC_R, PICA_OPC_G, PICA_OPC_B};
    switch (o->src) {
    case S_ZERO: case S_CONST: {                 /* zero: only as an unused input or in approximations */
        static const uint8_t zero[3] = {0, 0, 0};
        *src = PICA_SRC_CONSTANT;
        if (!kslot_color(k, o->src == S_CONST ? o->cv : zero, opr)) { approx(m, WII_GX_APPROX_TEV_CONST); *opr = PICA_OPC_COLOR; }
        break;
    }
    case S_PREV: case S_STAGE: *src = PICA_SRC_PREVIOUS; *opr = selop[o->sel]; break;
    case S_BUF: *src = PICA_SRC_PREVIOUS_BUFFER; *opr = selop[o->sel]; break;
    case S_TEX: *src = (uint8_t)(PICA_SRC_TEX0 + o->unit); *opr = selop[o->sel]; break;
    default: *src = PICA_SRC_PRIMARY; *opr = selop[o->sel]; break;
    }
    if (neg) *opr = (uint8_t)(*opr + 1);
}

static void put_alpha_op(MapCtx* m, KSlot* k, const Op* o, int neg, uint8_t* src, uint8_t* opr)
{
    static const uint8_t selop[5] = {PICA_OPA_ALPHA, PICA_OPA_ALPHA, PICA_OPA_R, PICA_OPA_G, PICA_OPA_B};
    if (o->src == S_ZERO || o->src == S_CONST) {
        static const uint8_t chop[4] = {PICA_OPA_R, PICA_OPA_G, PICA_OPA_B, PICA_OPA_ALPHA};
        const uint8_t v = o->src == S_ZERO ? 0 : o->cv[0];
        *src = PICA_SRC_CONSTANT;
        const int ch = kslot_gray(k, v);
        if (ch < 0) { approx(m, WII_GX_APPROX_TEV_CONST); *opr = PICA_OPA_ALPHA; }
        else *opr = chop[ch];
    } else {
        *src = o->src == S_TEX ? (uint8_t)(PICA_SRC_TEX0 + o->unit) : o->src == S_PRIM ? PICA_SRC_PRIMARY :
               o->src == S_BUF ? PICA_SRC_PREVIOUS_BUFFER : PICA_SRC_PREVIOUS;
        *opr = selop[o->sel];
    }
    if (neg) *opr = (uint8_t)(*opr + 1);
}

static uint8_t clamp255(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

/* Does a GX stage from s + 2 on read the color (part 0) or alpha (part 1) of TEV register r before a stage writes
 * that part again? t == ns stands for the TEV output, which is register 0 (PREV). */
static int read_later(const uint32_t* bp, unsigned ns, unsigned s, int r, int part)
{
    for (unsigned t = s + 1; t <= ns; t++) {
        int reads = 0, writes = 0;
        if (t == ns) reads = r == 0;
        else {
            const uint32_t ce = bp[0xC0 + 2 * t], ae = bp[0xC1 + 2 * t];
            for (int k = 0; k < 4; k++) {
                const unsigned ci = (ce >> (12 - 4 * k)) & 15, ai = (ae >> (13 - 3 * k)) & 7;
                if (part == 0 && ci == 2u * (unsigned)r) reads = 1;
                if (part == 1 && (ci == 2u * (unsigned)r + 1 || ai == (unsigned)r)) reads = 1;
            }
            writes = (int)(((part ? ae : ce) >> 22) & 3) == r;
        }
        if (reads && t >= s + 2) return 1;
        if (writes) return 0;
    }
    return 0;
}
static int s11(uint32_t x) { x &= 0x7FF; return (x & 0x400) ? (int)x - 0x800 : (int)x; }

/* GX -> PICA combiner translation. EXACT (same formula, up to 8-bit rounding) for: lerp with any of a, b, c, d
 * zero / c one / a == b; b c + d and a (1 - c) + d; the full a (1 - c) + b c + d as two MULTIPLY_ADD stages
 * (intermediate clamp cannot change the clamped result: all terms >= 0); d - x and d - (lerp) as two stages;
 * bias -1/2 on d + x (ADD_SIGNED); scale 2 and 4. Constants (C0-C2 never written by a stage, KONST, ONE, HALF)
 * share the stage's RGBA constant: gray values may use its alpha. A TEV register a stage wrote is readable only
 * while the combiner's PREVIOUS still holds it (one register at a time; the previous buffer is not used).
 * APPROXIMATED (counted): compare modes (-> d), bias +1/2 and bias with sub/mul/lerp, scale 1/2, clamp off
 * (PICA always clamps), forms needing PREVIOUS after it changed, > 2 different constants in a stage, swap tables
 * other than identity / broadcast, > 3 (texmap, texcoord) pairs (extra ones read white), both color channels
 * (channel 1 dropped), > 6 combiner stages (the rest dropped), indirect stages (regular coordinates used). */
typedef struct { int ntex; uint8_t unit_map_texmap[8], unit_map_texcoord[8]; int ras_chan, exact; } MapI;

static void tev_map_pass(const uint32_t bp[256], const uint32_t kregs[8], unsigned ntexgen, const WiiGxTevExtra* ex,
                         int maxunits, const uint8_t (*drop)[2], int ndrop, WiiPicaState* out, MapI* map,
                         uint64_t approx_counts[WII_GX_APPROX_COUNT])
{
    MapCtx m = { approx_counts, 1 };
    const uint8_t (*stage_tex)[2] = ex ? ex->stage_tex : NULL;
    const int ind_done = ex ? ex->ind_done : 0;
    memset(map, 0, sizeof *map);
    map->ras_chan = -1;
    const uint32_t gen = bp[0x00];
    const unsigned ns = ((gen >> 10) & 15) + 1;
    if (((gen >> 16) & 7) && !ind_done) approx(&m, WII_GX_APPROX_INDIRECT);
    uint8_t regs[4][4];
    int reg_clamped_c[4], reg_clamped_a[4];      /* an initial value outside 0..255: the constant is clamped */
    for (int i = 0; i < 4; i++) {
        const uint32_t ra = bp[0xE0 + 2 * i], bg = bp[0xE1 + 2 * i];
        const int v[4] = { s11(ra), s11(bg >> 12), s11(bg), s11(ra >> 12) };
        for (int k = 0; k < 4; k++) regs[i][k] = clamp255(v[k]);
        reg_clamped_c[i] = v[0] < 0 || v[0] > 255 || v[1] < 0 || v[1] > 255 || v[2] < 0 || v[2] > 255;
        reg_clamped_a[i] = v[3] < 0 || v[3] > 255;
    }
    uint8_t kons[4][4];
    for (int i = 0; i < 4; i++) {
        const uint32_t ra = kregs[2 * i], bg = kregs[2 * i + 1];
        kons[i][0] = (uint8_t)(ra & 0xFF); kons[i][1] = (uint8_t)((bg >> 12) & 0xFF); kons[i][2] = (uint8_t)(bg & 0xFF); kons[i][3] = (uint8_t)((ra >> 12) & 0xFF);
    }
    uint8_t swaps[4][4];
    for (int t = 0; t < 4; t++) {
        const uint32_t a = bp[0xF6 + 2 * t], b = bp[0xF7 + 2 * t];
        swaps[t][0] = a & 3; swaps[t][1] = (a >> 2) & 3; swaps[t][2] = b & 3; swaps[t][3] = (b >> 2) & 3;
    }
    static const uint8_t frac8[8] = {255, 223, 191, 159, 128, 96, 64, 32};   /* 1, 7/8 ... 1/8 */
    int cprev = -1, aprev = -1;                 /* TEV register the PICA previous holds (color / alpha part) */
    int cwritten[4] = {0}, awritten[4] = {0};
    int ps = 0;                                 /* PICA stages used */
    /* TEV register the combiner buffer holds for the next PICA stage (now) and after it (next); -1 = none */
    int buf_now_c = -1, buf_next_c = -1, buf_now_a = -1, buf_next_a = -1;
    out->buf_upd_rgb = out->buf_upd_a = 0;
    memset(out->buf_color, 0, sizeof out->buf_color);
    for (unsigned s = 0; s < ns; s++) {
        const uint32_t order = bp[0x28 + s / 2] >> (12 * (s & 1));
        const uint32_t ksel = bp[0xF6 + s / 2] >> (10 * (s & 1));
        const uint32_t ce = bp[0xC0 + 2 * s], ae = bp[0xC1 + 2 * s];
        unsigned texmap = order & 7, texcoord = (order >> 3) & 7;
        const unsigned texen = (order >> 6) & 1, chan = (order >> 7) & 7;
        if (stage_tex && stage_tex[s][0] != 0xFF) { texmap = stage_tex[s][0]; texcoord = stage_tex[s][1]; }
        const unsigned kc = (ksel >> 4) & 31, ka = (ksel >> 9) & 31;
        const uint8_t* ts = swaps[(ae >> 2) & 3];
        const uint8_t* rs = swaps[ae & 3];
        /* texture unit for this stage */
        int unit = -1, tex_white = 0;
        if (texen && texcoord < ntexgen) {
            for (int u = 0; u < map->ntex; u++)
                if (map->unit_map_texmap[u] == texmap && map->unit_map_texcoord[u] == texcoord) unit = u;
            int dropped = 0;
            for (int i = 0; i < ndrop; i++) if (drop[i][0] == texmap && drop[i][1] == texcoord) dropped = 1;
            if (unit < 0) {
                if (!dropped && map->ntex < maxunits) { unit = map->ntex++; map->unit_map_texmap[unit] = (uint8_t)texmap; map->unit_map_texcoord[unit] = (uint8_t)texcoord; }
                else { approx(&m, WII_GX_APPROX_TEX_UNITS); tex_white = 1; }
            }
        }
        int chan_ok = chan == 0 || chan == 1;
        /* inputs */
        Op ci[16], ai[8];
        /* color: 0 CPREV 1 APREV 2 C0 3 A0 4 C1 5 A1 6 C2 7 A2 8 TEXC 9 TEXA 10 RASC 11 RASA 12 ONE 13 HALF 14 KONST 15 ZERO */
        for (int r = 0; r < 4; r++) {
            if (cprev == r) ci[2 * r] = op_src(S_PREV, SEL_RGB, 0);
            else if (!cwritten[r]) { ci[2 * r] = op_const3(regs[r][0], regs[r][1], regs[r][2]); if (reg_clamped_c[r]) ci[2 * r].unit = 0xFE; }
            else if (buf_now_c == r) ci[2 * r] = op_src(S_BUF, SEL_RGB, (uint8_t)r);
            else { ci[2 * r] = op_src(S_PREV, SEL_RGB, 0); ci[2 * r].unit = 0xFF; }          /* lost: marked */
            if (aprev == r) ai[r] = op_src(S_PREV, SEL_A, 0);
            else if (!awritten[r]) { ai[r] = op_const3(regs[r][3], regs[r][3], regs[r][3]); if (reg_clamped_a[r]) ai[r].unit = 0xFE; }
            else if (buf_now_a == r) ai[r] = op_src(S_BUF, SEL_A, (uint8_t)r);
            else { ai[r] = op_src(S_PREV, SEL_A, 0); ai[r].unit = 0xFF; }
            ci[2 * r + 1] = ai[r];
        }
        /* texture with its swap */
        Op texc, texa, texa_c;                    /* texa_c: texture alpha as a color input */
        if (unit >= 0) {
            uint8_t csel;
            if (ts[0] == 0 && ts[1] == 1 && ts[2] == 2) csel = SEL_RGB;
            else if (ts[0] == ts[1] && ts[1] == ts[2]) csel = ts[0] == 3 ? SEL_A : (uint8_t)(SEL_R + ts[0]);
            else { approx(&m, WII_GX_APPROX_TEV_SWAP); csel = SEL_RGB; }
            texc = op_src(S_TEX, csel, (uint8_t)unit);
            texa = op_src(S_TEX, ts[3] == 3 ? SEL_A : (uint8_t)(SEL_R + ts[3]), (uint8_t)unit);
        } else if (tex_white) {
            /* a texture past the 3 units reads its mean color (with the swap table) */
            static const uint8_t white[4] = {255, 255, 255, 255};
            const uint8_t* av = ex && texmap < 8 ? ex->tex_avg[texmap] : white;
            texc = op_const3(av[ts[0]], av[ts[1]], av[ts[2]]);
            texa = op_const3(av[ts[3]], av[ts[3]], av[ts[3]]);
            texa_c = texa;
        }
        else { texc = op_zero(); texa = op_zero(); }
        Op rasc, rasa;
        if (chan_ok) {
            uint8_t csel;
            if (rs[0] == 0 && rs[1] == 1 && rs[2] == 2) csel = SEL_RGB;
            else if (rs[0] == rs[1] && rs[1] == rs[2]) csel = rs[0] == 3 ? SEL_A : (uint8_t)(SEL_R + rs[0]);
            else { approx(&m, WII_GX_APPROX_TEV_SWAP); csel = SEL_RGB; }
            rasc = op_src(S_PRIM, csel, 0);
            rasa = op_src(S_PRIM, rs[3] == 3 ? SEL_A : (uint8_t)(SEL_R + rs[3]), 0);
        } else { rasc = op_zero(); rasa = op_zero(); }
        Op kcol, kalp;
        if (kc < 8) kcol = op_const3(frac8[kc], frac8[kc], frac8[kc]);
        else if (kc >= 12 && kc <= 15) kcol = op_const3(kons[kc - 12][0], kons[kc - 12][1], kons[kc - 12][2]);
        else if (kc >= 16) { const uint8_t v = kons[(kc - 16) & 3][(kc - 16) >> 2]; kcol = op_const3(v, v, v); }
        else kcol = op_zero();
        if (ka < 8) kalp = op_const3(frac8[ka], frac8[ka], frac8[ka]);
        else if (ka >= 16) { const uint8_t v = kons[(ka - 16) & 3][(ka - 16) >> 2]; kalp = op_const3(v, v, v); }
        else kalp = op_zero();
        if (!tex_white) texa_c = texa;
        ci[8] = texc; ci[9] = texa_c; ci[10] = rasc; ci[11] = rasa;
        ci[12] = op_const3(255, 255, 255); ci[13] = op_const3(128, 128, 128); ci[14] = kcol; ci[15] = op_zero();
        ai[4] = texa; ai[5] = rasa; ai[6] = kalp; ai[7] = op_zero();
        const int cin[4] = { (int)((ce >> 12) & 15), (int)((ce >> 8) & 15), (int)((ce >> 4) & 15), (int)(ce & 15) };
        const int ain[4] = { (int)((ae >> 13) & 7), (int)((ae >> 10) & 7), (int)((ae >> 7) & 7), (int)((ae >> 4) & 7) };
        int uses_ras = 0;
        for (int k = 0; k < 4; k++) {
            if (ci[cin[k]].unit == 0xFF && ci[cin[k]].src == S_PREV) { approx(&m, WII_GX_APPROX_TEV_REG); ci[cin[k]].unit = 0; }
            if (ai[ain[k]].unit == 0xFF && ai[ain[k]].src == S_PREV) { approx(&m, WII_GX_APPROX_TEV_REG); ai[ain[k]].unit = 0; }
            if (ci[cin[k]].unit == 0xFE && ci[cin[k]].src <= S_CONST) approx(&m, WII_GX_APPROX_TEV_FORM);
            if (ai[ain[k]].unit == 0xFE && ai[ain[k]].src <= S_CONST) approx(&m, WII_GX_APPROX_TEV_FORM);
            if (cin[k] == 10 || cin[k] == 11 || ain[k] == 5) uses_ras = 1;
        }
        if (uses_ras && chan_ok) {
            if (map->ras_chan < 0) map->ras_chan = (int)chan;
            else if (map->ras_chan != (int)chan) approx(&m, WII_GX_APPROX_COLOR1);
        }
        HalfOp ch[4], ah[4];
        /* alpha first: the constants its first PICA stage needs are reserved when the color part is split */
        const int na = expand(&m, ai[ain[0]], ai[ain[1]], ai[ain[2]], ai[ain[3]], ae, 1, ah, NULL);
        KSlot apre; memset(&apre, 0, sizeof apre);
        {
            const int nin = ah[0].func == PICA_REPLACE ? 1 : (ah[0].func == PICA_INTERPOLATE || ah[0].func == PICA_MULTIPLY_ADD) ? 3 : 2;
            for (int j = 0; j < nin; j++)
                if (ah[0].in[j].src == S_CONST || ah[0].in[j].src == S_ZERO) kslot_gray(&apre, ah[0].in[j].src == S_CONST ? ah[0].in[j].cv[0] : 0);
        }
        const int nc = expand(&m, ci[cin[0]], ci[cin[1]], ci[cin[2]], ci[cin[3]], ce, 0, ch, &apre);
        const int nn = nc > na ? nc : na;
        /* a second half-stage reading the GX PREV through PICA previous would see this stage's intermediate */
        for (int i = 1; i < nc; i++) for (int k = 0; k < 3; k++) if (ch[i].in[k].src == S_PREV) approx(&m, WII_GX_APPROX_TEV_FORM);
        for (int i = 1; i < na; i++) for (int k = 0; k < 3; k++) if (ah[i].in[k].src == S_PREV) approx(&m, WII_GX_APPROX_TEV_FORM);
        const int cd = (int)((ce >> 22) & 3), ad = (int)((ae >> 22) & 3);
        for (int i = 0; i < nn; i++) {
            if (ps >= WII_PICA_STAGES) { approx(&m, WII_GX_APPROX_TEV_STAGES); break; }
            const int p = ps;
            WiiPicaStage* st = &out->st[ps++];
            memset(st, 0, sizeof *st);
            KSlot k; memset(&k, 0, sizeof k);
            const HalfOp pass_c = { PICA_REPLACE, 0, { op_src(S_STAGE, SEL_RGB, 0) }, {0}, 0 };
            const HalfOp pass_a = { PICA_REPLACE, 0, { op_src(S_STAGE, SEL_A, 0) }, {0}, 0 };
            const HalfOp* hc = i < nc ? &ch[i] : &pass_c;
            const HalfOp* ha = i < na ? &ah[i] : &pass_a;
            for (int j = 0; j < 3; j++) {                 /* the buffer must still hold what was resolved */
                if (hc->in[j].src == S_BUF && hc->in[j].unit != (hc->in[j].sel == SEL_A ? buf_now_a : buf_now_c)) approx(&m, WII_GX_APPROX_TEV_REG);
                if (ha->in[j].src == S_BUF && ha->in[j].unit != buf_now_a) approx(&m, WII_GX_APPROX_TEV_REG);
            }
            buf_now_c = buf_next_c; buf_now_a = buf_next_a;
            if (i == nn - 1) {                           /* this PICA stage's output is the GX register's value */
                if (buf_now_c == cd) buf_now_c = -1;      /* the buffer copy of cd / ad is stale from now on */
                if (buf_now_a == ad) buf_now_a = -1;
                if (p < 4 && read_later(bp, ns, s, cd, 0)) { out->buf_upd_rgb |= (uint8_t)(1u << p); buf_next_c = cd; }
                else if (buf_next_c == cd) buf_next_c = -1;
                if (p < 4 && read_later(bp, ns, s, ad, 1)) { out->buf_upd_a |= (uint8_t)(1u << p); buf_next_a = ad; }
                else if (buf_next_a == ad) buf_next_a = -1;
            }
            st->func_rgb = hc->func; st->scale_rgb = hc->scale;
            st->func_a = ha->func; st->scale_a = ha->scale;
            const int nin_c = hc->func == PICA_REPLACE ? 1 : (hc->func == PICA_INTERPOLATE || hc->func == PICA_MULTIPLY_ADD) ? 3 : 2;
            const int nin_a = ha->func == PICA_REPLACE ? 1 : (ha->func == PICA_INTERPOLATE || ha->func == PICA_MULTIPLY_ADD) ? 3 : 2;
            /* constants: colored color operands take the RGB slot first, then the alpha half, then the rest */
            for (int j = 0; j < 3; j++) {
                if (j < nin_c && op_is_color_const(&hc->in[j])) put_color_op(&m, &k, &hc->in[j], hc->neg[j], &st->src_rgb[j], &st->op_rgb[j]);
                else if (j >= nin_c) { st->src_rgb[j] = PICA_SRC_PREVIOUS; st->op_rgb[j] = PICA_OPC_COLOR; }
            }
            for (int j = 0; j < 3; j++) {
                if (j < nin_a) put_alpha_op(&m, &k, &ha->in[j], ha->neg[j], &st->src_a[j], &st->op_a[j]);
                else { st->src_a[j] = PICA_SRC_PREVIOUS; st->op_a[j] = PICA_OPA_ALPHA; }
            }
            for (int j = 0; j < nin_c; j++)
                if (!op_is_color_const(&hc->in[j])) put_color_op(&m, &k, &hc->in[j], hc->neg[j], &st->src_rgb[j], &st->op_rgb[j]);
            memcpy(st->konst, k.v, 4);
        }
        cwritten[cd] = 1; cprev = cd; awritten[ad] = 1; aprev = ad;
    }
    /* the TEV output is the last stage's result whatever its destination register (Dolphin PixelShaderGen:
       "The results of the last texenv stage are put onto the screen, regardless of the used destination register"),
       which is what the last combiner stage outputs: nothing to add. */
    if (ps == 0) {                               /* cannot happen (ns >= 1) but keep the program valid */
        memset(&out->st[0], 0, sizeof out->st[0]);
        out->st[0].src_rgb[0] = out->st[0].src_a[0] = PICA_SRC_PRIMARY; ps = 1;
    }
    out->nstages = ps;
    if (map->ras_chan < 0) map->ras_chan = 0;
    map->exact = m.exact;
}

static int func_inputs(unsigned f) { return f == PICA_REPLACE ? 1 : (f == PICA_INTERPOLATE || f == PICA_MULTIPLY_ADD || f == PICA_ADD_MULTIPLY) ? 3 : 2; }

void wii_gx_tev_map(const uint32_t bp[256], const uint32_t kregs[8], unsigned ntexgen, const WiiGxTevExtra* ex,
                    WiiPicaState* out, WiiGxTevMap* map, uint64_t approx_counts[WII_GX_APPROX_COUNT])
{
    /* distinct (texmap, texcoord) pairs the stages read */
    const unsigned ns = ((bp[0x00] >> 10) & 15) + 1;
    uint8_t pairs[16][2]; int np = 0;
    for (unsigned s = 0; s < ns; s++) {
        const uint32_t order = bp[0x28 + s / 2] >> (12 * (s & 1));
        unsigned tm = order & 7, tc = (order >> 3) & 7;
        if (!((order >> 6) & 1) || tc >= ntexgen) continue;
        if (ex && ex->stage_tex && ex->stage_tex[s][0] != 0xFF) { tm = ex->stage_tex[s][0]; tc = ex->stage_tex[s][1]; }
        int seen = 0;
        for (int i = 0; i < np; i++) if (pairs[i][0] == tm && pairs[i][1] == tc) seen = 1;
        if (!seen) { pairs[np][0] = (uint8_t)tm; pairs[np][1] = (uint8_t)tc; np++; }
    }
    MapI mi;
    uint8_t drop[16][2]; int nd = 0;
    if (np > WII_PICA_TEXUNITS) {
        /* pass 1 with a unit per pair: which pairs the combiner program reads in color, in alpha */
        uint64_t dummy[WII_GX_APPROX_COUNT];
        WiiPicaState tmp;
        tev_map_pass(bp, kregs, ntexgen, ex, 8, NULL, 0, &tmp, &mi, dummy);
        int use_c[8] = {0}, use_a[8] = {0};
        for (int p = 0; p < tmp.nstages; p++) {
            const WiiPicaStage* q = &tmp.st[p];
            for (int j = 0; j < func_inputs(q->func_rgb); j++)
                if (q->src_rgb[j] >= PICA_SRC_TEX0 && q->src_rgb[j] < PICA_SRC_TEX0 + 8) use_c[q->src_rgb[j] - PICA_SRC_TEX0] = 1;
            for (int j = 0; j < func_inputs(q->func_a); j++)
                if (q->src_a[j] >= PICA_SRC_TEX0 && q->src_a[j] < PICA_SRC_TEX0 + 8) use_a[q->src_a[j] - PICA_SRC_TEX0] = 1;
        }
        int keep[8];
        for (int u = 0; u < mi.ntex; u++) keep[u] = 1;
        for (int k = mi.ntex; k > WII_PICA_TEXUNITS; k--) {
            int best = -1, bscore = -1;
            for (int u = 0; u < mi.ntex; u++) {
                if (!keep[u]) continue;
                const unsigned tm = mi.unit_map_texmap[u];
                const int known = ex && tm < 8 && ((ex->avg_known >> tm) & 1);
                const int score = !use_c[u] && !use_a[u] ? 9 : (use_a[u] ? 0 : 2) + known;
                if (score >= bscore) { bscore = score; best = u; }        /* ties: the later pair */
            }
            keep[best] = 0;
            drop[nd][0] = mi.unit_map_texmap[best]; drop[nd][1] = mi.unit_map_texcoord[best]; nd++;
        }
    }
    tev_map_pass(bp, kregs, ntexgen, ex, WII_PICA_TEXUNITS, (const uint8_t (*)[2])drop, nd, out, &mi, approx_counts);
    memset(map, 0, sizeof *map);
    map->ntex = mi.ntex < WII_PICA_TEXUNITS ? mi.ntex : WII_PICA_TEXUNITS;
    for (int u = 0; u < map->ntex; u++) { map->unit_map_texmap[u] = mi.unit_map_texmap[u]; map->unit_map_texcoord[u] = mi.unit_map_texcoord[u]; }
    map->ras_chan = mi.ras_chan; map->exact = mi.exact;
    map->ndrop = nd < 4 ? nd : 4;
    for (int i = 0; i < map->ndrop; i++) { map->drop_texmap[i] = drop[i][0]; map->drop_texcoord[i] = drop[i][1]; }
}

/* =============================================================== GP state */
#define XF_SIZE 0x1100
static uint64_t g_tevc_hits, g_tevc_misses;      /* wii_gx_tev_map cache (update_state) */
/* XF feature profile (vertices), for moving the transform to the PICA shader: [0] all, [1] per-vertex position
 * matrix index, [2] per-vertex texture matrix index, [3] lit (a channel with lights), [4] dual texgen (post
 * matrices), [5] texgen from position/normal, [6] perspective, [7] 2+ texgens, [8] texgen from color */
static uint64_t g_xfp[9];
/* Bumped by everything the fast vertex path's plan is made from (CP registers, XF registers >= 0x1000, update_state,
 * EFB copies, init); never reset, so a plan of an earlier init is never taken for current. */
static uint32_t g_vgen = 1;
static uint32_t g_view_gen = 1;                  /* bumped when viewport / projection (XF 0x101A-0x1026) or the EFB rectangle change */
static uint32_t g_dc_view, g_clip_view;          /* the g_view_gen G_dc's / view_clip's constants were made at (0: not made) */
static uint8_t g_tev_dirty = 1;                  /* a TEV register changed (BP_TEV) */
/* XF matrix rows 0..65 written since the last backend xf_draw (the GPU transform's uniform mirror; wii_gx.h WiiGxXf) */
static uint32_t g_xf_dirty[3] = {~0u, ~0u, 3u};
typedef struct TexEntry {
    uint32_t addr, w, h, fmt, tlut;              /* key (tlut = BP texture TLUT register, 0 if no palette) */
    uint64_t tlut_hash, hash;
    uint64_t checked_frame, used_frame;
    uint64_t samp, full_frame;                   /* sampled hash; frame of the last full hash */
    uint32_t gen; uint8_t gen_ok;                /* reports of its pages (page_gen) before the last full hash */
    uint8_t idle_reports;                        /* reports in a row that did not change it (something else in its pages) */
    uint32_t ck_at, ck_h1, ck_h2, ck_gen;        /* hash_step: bytes looked at, the hash so far, the reports when it began */
    WiiGxTex tex;
    size_t bytes;
    int live;
    int next;                                    /* hash chain */
} TexEntry;

#define TEX_BUCKETS 4096
#define TE_BLOCK 64
#define TE(i) (&G.te[(i) / TE_BLOCK][(i) % TE_BLOCK])
#define BAKE_SLOTS 128
#define EFB_DESTS 64
#define SOLIDS 16
static struct {
    WiiGxBackend be;
    WiiGxRamFn ram;
    uint32_t cp[256];
    union { uint32_t xf[XF_SIZE]; float xfm[XF_SIZE]; };   /* XF memory: words / the same as floats */
    uint32_t bp[256];
    uint32_t bpmask;
    uint32_t kregs[8];
    struct { uint8_t* data; uint32_t len; uint64_t hash; } tlut[1024];
    int drawing, frame_open;
    int rect_x, rect_y, rect_w, rect_h;          /* last EFB -> XFB copy */
    struct EfbTex { uint32_t addr, last, used; int is_flat; uint8_t flat[4]; uint64_t content; int now_part, part_of[4]; int16_t part[4]; uint32_t tile; WiiGxTex tex, other; uint32_t other_used; } efb[EFB_DESTS];   /* EFB -> texture copies by RAM
                                                    address; frames of the last copy, the last use; one colour (then tex is not read); what made tex (0: not known) */
    int n_efb;
    uint32_t efb_filter[8];                      /* a bit per hash of the addresses in efb[] (efb_bit) */
    /* carry-over of a command cut at the end of a buffer */
    uint8_t* carry; size_t carry_len, carry_cap;
    /* vertex scratch */
    WiiPicaVtx* tv; size_t tv_cap;               /* transformed vertices of one draw */
    uint16_t* idx; size_t idx_cap;               /* triangle list: indices into tv */
    /* texture cache */
    uint32_t drawn_now, drawn_prev;              /* guest frame number of the frame the backend draws / of the one it drew before */
    TexEntry** te; int n_te; size_t cap_te; int free_te;     /* in blocks that stay where they are: states and held runs point into them */
    int bucket[TEX_BUCKETS];
    size_t tex_bytes, tex_budget;
    uint8_t* lin; size_t lin_cap;
    WiiGxTex white;
    uint64_t tex_key;                            /* content key of what texture() returned last (0: none) */
    /* indirect stages baked into textures (see bake_indirect) */
    struct { uint64_t key, used_frame; WiiGxTex tex; } bake[BAKE_SLOTS];
    struct { const WiiGxTex* tex; uint8_t wrap_s, wrap_t, linear; float div_s, div_t; } stage_bake[16];
    struct { uint32_t used; WiiGxTex tex; } solid[SOLIDS];   /* 8x8 textures of one colour (tex.avg) */
    float unit_div[WII_PICA_TEXUNITS][2];        /* texcoord multipliers per unit (indirect scale) */
    uint8_t unit_seam[WII_PICA_TEXUNITS]; unsigned seams;       /* small_ok's bad axes per unit, of any unit */
    /* cached pixel state */
    int state_dirty;
    int dead_may;                                /* a run in state st may change nothing (state_dead with the most favourable vertex colours) */
    WiiPicaState st;
    WiiGxTevMap map;
    WiiGxStats stats;
} G;

const WiiGxStats* wii_gx_stats(void) { G.stats.tex_held = G.tex_bytes; return &G.stats; }
void (*wii_gx_debug_draw)(const uint32_t bp[256], const uint32_t kregs[8], unsigned ntexgen, const WiiPicaState* st,
                          const WiiGxTevMap* map, unsigned prim, unsigned count, const WiiPicaVtx* verts, unsigned nverts);

int wii_gx_ram_kind;
static const uint8_t* ram_ptr(uint32_t addr, uint32_t len)
{
    return G.ram ? G.ram(addr, len) : NULL;
}

static void* grow(void* p, size_t* cap, size_t need, size_t elem)
{
    if (need <= *cap) return p;
    size_t n = *cap ? *cap : 1024;
    while (n < need) n *= 2;
    void* q = realloc(p, n * elem);
    if (!q) { fprintf(stderr, "wii_gx: out of memory (%zu bytes)\n", n * elem); abort(); }
    *cap = n;
    return q;
}

/* Texture change detection. The full hash of every texture in use, every frame, was 36% of wii_gx.c's CPU time on
 * the 1-1 dump (host, 1.26 MB per frame). Now: every frame a hash of 64 words spread over the texture; the full
 * hash when that changes and at least every TEX_FULL_EVERY frames per texture (staggered). A texture rewritten in
 * place without any of the 64 sampled words changing is seen up to TEX_FULL_EVERY frames late.
 * With wii_gx_ram_reported: no hash without a report, a full hash at a report; the 64 words only for a texture whose
 * reports were TEX_IDLE_REPORTS times in a row about something else in its pages.
 * The full hash that comes only because time has passed is taken in pieces (hash_step), so many bytes a frame for all textures together.
 * Until 2026-12-23 it was taken at once: the textures of a level are loaded in one frame and became due in one frame again (the delay by
 * their address did not help, large ones have the same low bits). 1-1 in Azahar: 36 ms, every 267 frames. */
#define TEX_IDLE_REPORTS 8
#define TEX_FULL_EVERY 32
#define TEX_STEP_QUIET 16384u                    /* bytes a frame: nothing was reported, a safety net */
#define TEX_STEP_SAMPLED 32768u                  /* ... : reported, or no reports at all, and the 64 words are the same */
#define TEX_SAMPLE_WORDS 64
static uint64_t hash_sample(const uint8_t* p, size_t n)
{
    uint32_t h1 = 0x811C9DC5u, h2 = 0x9E3779B9u;
    const size_t words = n / 4, step = words / TEX_SAMPLE_WORDS;
    for (size_t k = 0; k < TEX_SAMPLE_WORDS; k++) {
        uint32_t w; memcpy(&w, p + 4 * (k * step + (k * 7) % (step ? step : 1)), 4);
        h1 = (h1 ^ w) * 16777619u;
        h2 = ((h2 + w) * 0x85EBCA6Bu); h2 ^= h2 >> 13;
    }
    return (uint64_t)h1 << 32 | h2;
}

static uint64_t hash_bytes(const uint8_t* p, size_t n)
{
    uint32_t h1 = 0x811C9DC5u, h2 = 0x9E3779B9u;
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        uint32_t w; memcpy(&w, p + i, 4);
        h1 = (h1 ^ w) * 16777619u;
        h2 = ((h2 + w) * 0x85EBCA6Bu); h2 ^= h2 >> 13;
    }
    for (; i < n; i++) { h1 = (h1 ^ p[i]) * 16777619u; h2 += p[i]; }
    return (uint64_t)h1 << 32 | h2;
}

/* A part of e's periodic full hash. 1: no difference so far (when the last byte was looked at: e counts as checked from now on);
 * 0: something is different, the caller takes the full hash at once and goes by that (the texture may have changed between two parts) */
static int hash_step(TexEntry* e, const uint8_t* p, size_t n, int sampled, uint32_t gen)
{
    static uint64_t frame; static uint32_t left[2];
    if (frame != G.stats.frames + 1) { frame = G.stats.frames + 1; left[0] = TEX_STEP_QUIET; left[1] = TEX_STEP_SAMPLED; }
    if (n & 3) return 0;                         /* (never: whole blocks) */
    if (!e->ck_at) { e->ck_h1 = 0x811C9DC5u; e->ck_h2 = 0x9E3779B9u; e->ck_gen = gen; }
    const uint32_t k = n - e->ck_at < left[sampled] ? (uint32_t)(n - e->ck_at) : left[sampled];
    uint32_t h1 = e->ck_h1, h2 = e->ck_h2;       /* hash_bytes */
    for (const uint8_t* q = p + e->ck_at, *end = q + k; q != end; q += 4) {
        uint32_t w; memcpy(&w, q, 4);
        h1 = (h1 ^ w) * 16777619u;
        h2 = ((h2 + w) * 0x85EBCA6Bu); h2 ^= h2 >> 13;
    }
    left[sampled] -= k; e->ck_at += k; e->ck_h1 = h1; e->ck_h2 = h2;
    G.stats.tex_hashed_bytes += k;
    if (e->ck_at < n) return 1;
    e->ck_at = 0;
    if (((uint64_t)h1 << 32 | h2) != e->hash) return 0;
    e->full_frame = G.stats.frames;
    if (!sampled) G.stats.tex_checks++;
    else if (e->ck_gen == gen) { e->gen = gen; e->gen_ok = wii_gx_ram_reported != 0; }
    return 1;
}

/* ---------------------------------------------------------------- vertex cache (wii_gx.h) */
int wii_gx_opt_state_check;
int wii_gx_opt_boxes;
int wii_gx_opt_vcache = 1, wii_gx_opt_vc_check = 0, wii_gx_ram_reported = 0;
static uint32_t g_page_gen[WII_GX_PAGES];        /* changes reported per page of guest RAM; written by the game's thread */
static inline uint32_t vc_offset(uint32_t addr)  /* guest address -> offset in MEM1 + module RAM, MEM2 (both layouts) */
{
    const uint32_t p = addr & 0x3FFFFFFFu;
    return p >= 0x10000000u ? p - 0x10000000u + 0x01E00000u : p;
}
void wii_gx_touch(uint32_t addr, uint32_t len)
{
    if (!len) return;
    const uint32_t a = vc_offset(addr) >> WII_GX_PAGE_SHIFT, b = (vc_offset(addr) + (len - 1)) >> WII_GX_PAGE_SHIFT;
    __atomic_thread_fence(__ATOMIC_RELEASE);     /* a reader that sees the new count sees the new bytes */
    for (uint32_t i = a; i <= b && i < WII_GX_PAGES; i++)
        __atomic_store_n(&g_page_gen[i], __atomic_load_n(&g_page_gen[i], __ATOMIC_RELAXED) + 1u, __ATOMIC_RELAXED);
}

static uint32_t page_gen(uint32_t addr, uint32_t len)   /* reports so far for these bytes; read BEFORE the bytes */
{
    uint32_t g = 0;
    const uint32_t b = (vc_offset(addr) + (len - 1)) >> WII_GX_PAGE_SHIFT;
    for (uint32_t k = vc_offset(addr) >> WII_GX_PAGE_SHIFT; k <= b && k < WII_GX_PAGES; k++) g += __atomic_load_n(&g_page_gen[k], __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return g;
}

enum { VC_FREE, VC_SEEN, VC_READY, VC_NEVER };
#define VC_RANGES (1 + WII_GX_XF_INPUTS)
typedef struct VcEnt {
    uint32_t ga, sig;                            /* key: offset of the run's first draw in guest RAM, plan signature */
    uint32_t len, total, nidx, bytes, cap;       /* stream bytes, vertices, indices; vertex bytes used, bytes held */
    uint8_t* data;                               /* vertex data, the indices behind it */
    uint32_t gen;                                /* sum of the page counts when it was converted */
    uint32_t used, checked;                      /* frame of the last use / last comparison */
    uint8_t state, nr, fills, hold;              /* hold: unchanged uses to wait for before the next conversion */
    uint16_t draws;
    uint8_t nrm_unit, nrm_same;                  /* WiiGxXf nrm_unit, nrm_same, box of the converted data */
    float box[6], tbox[WII_PICA_TEXUNITS][4];    /* ... and of its texture coordinates as stored (tc_boxes) */
    uint32_t nchunk;                             /* behind the indices (chunk_room), 0: none */
    struct { uint16_t a, b; } r[VC_RANGES];      /* pages the data came from: [0] the list itself */
} VcEnt;
#define VC_ENTS 2048u
#define VC_PROBE 8u
#define VC_RESET_MIN 120u                        /* frames between two resets of a full pool */
static struct {
    int on, want_reset;
    uint8_t* pool; size_t cap, used;
    uint32_t last_reset;
    VcEnt* ent;
    VcEnt* fill;                                 /* the entry of the run being converted now (vc_draw -> xf_run) */
    uint32_t fill_len;                           /* its stream bytes */
    uint32_t check_frame;                        /* frame of the last comparison + 1: one a frame, the others wait (they became due together) */
} g_vc;

/* ---------------------------------------------------------------- a left-out frame, drawn after all
 * The backend leaves frames out while the GPU is busy (frame_begin returns 0). Of the game's EFB copies 20 - 60 small ones come
 * in every frame (measured in ten dumps: the last one to the same address is 1, at most 4 frames old): the next drawn frame makes
 * them again. But it also takes a picture of the whole screen once and shows it as long as a menu or a scene change lasts. Lost
 * with its frame, the menu shows whatever the memory of that texture held before. So the commands of a left-out frame are kept,
 * and when it copies to an address that has had no copy lately, it runs again from its first draw on up to that copy, drawn this
 * time (wii_gx_must_draw), and goes on as a drawn frame. */
#define REC_MOST ((size_t)16 << 20)              /* bytes of commands kept at most */
#define COPY_REGULAR 4u                          /* frames */
int wii_gx_opt_redo = 1, wii_gx_must_draw, wii_gx_want_idle, wii_gx_efb_anew, wii_gx_copy_no_room;
unsigned wii_gx_efb_row = 1024;
static struct {
    int on, redo;                                /* a left-out frame is being kept / runs again */
    uint8_t* b; size_t len, cap;                 /* its commands in the buffers before the current one */
    const uint8_t* buf; size_t n;                /* the current buffer */
    size_t top, from;                            /* in it: the top-level command run() is at / the first one of the frame */
    unsigned copies, seen;                       /* its copies to textures so far / in the second run */
    struct { uint32_t cp[256], xf[XF_SIZE], bp[256], bpmask, kregs[8]; }* at;                       /* registers at its first draw */
    struct RecTlut { unsigned tmem; uint8_t* data; uint32_t len; uint64_t hash; }* old; size_t n_old, cap_old;    /* palettes it has replaced */
    uint32_t saved[32];                          /* a bit per palette in old[] */
    jmp_buf back;
} g_rec;
static void rec_end(void)
{
    for (size_t i = 0; i < g_rec.n_old; i++) free(g_rec.old[i].data);
    g_rec.n_old = 0; g_rec.len = 0; g_rec.on = 0;
    memset(g_rec.saved, 0, sizeof g_rec.saved);
}
static void plans_reset(void);
static void tiles_drop(void);
void wii_gx_init(const WiiGxBackend* be, WiiGxRamFn ram, size_t tex_budget_bytes)
{
    tiles_drop();
    wii_gx_shutdown();
    memset(&G, 0, sizeof G);
    if (be) G.be = *be;
    G.ram = ram;
    G.bpmask = 0xFFFFFF;
    G.rect_w = 640; G.rect_h = 456;
    g_vgen++; g_tev_dirty = 1;
    g_view_gen++;
    plans_reset();                               /* (other RAM) */
    g_xf_dirty[0] = g_xf_dirty[1] = ~0u; g_xf_dirty[2] = 3u;   /* the backend's uniform mirror: everything new */
    G.tex_budget = tex_budget_bytes;
    G.free_te = -1;
    for (int i = 0; i < TEX_BUCKETS; i++) G.bucket[i] = -1;
    G.state_dirty = 1;
    /* vertex cache */
    memset(&g_vc, 0, sizeof g_vc);
    if (wii_gx_opt_vcache && G.be.vc_pool && G.be.xf_draw && G.be.xf_alloc) {
        g_vc.pool = G.be.vc_pool(G.be.user, &g_vc.cap);
        g_vc.ent = calloc(VC_ENTS, sizeof *g_vc.ent);
        g_vc.on = g_vc.pool && g_vc.cap && g_vc.ent;
        if (g_vc.on) G.stats.vc_pool_bytes = g_vc.cap;
    }
    /* the white texture: stands in for what cannot be decoded */
    G.white.w = G.white.h = 8; G.white.iw = G.white.ih = 8;
    memset(G.white.avg, 255, 4); G.white.id = 1;
    if (G.be.tex_alloc) {
        G.white.fmt = WII_PICA_TEX_RGBA8;
        G.white.handle = G.be.tex_alloc(G.be.user, 8, 8, WII_PICA_TEX_RGBA8, &G.white.data);
        if (G.white.data) memset(G.white.data, 0xFF, 8 * 8 * 4);
        if (G.be.tex_upload) G.be.tex_upload(G.be.user, G.white.handle);
    }
}

/* what the runs of the last frame left in the EFB beside the picture: a name for its content */
static struct Left { int x0, y0, x1, y1; uint64_t name; } g_left[8]; static int g_nleft;
static void left_gone(int x0, int y0, int x1, int y1)
{
    int n = 0;
    for (int i = 0; i < g_nleft; i++) if (!(g_left[i].x0 < x1 && g_left[i].x1 > x0 && g_left[i].y0 < y1 && g_left[i].y1 > y0)) g_left[n++] = g_left[i];
    g_nleft = n;
}
static void skip_reset(void);
void wii_gx_shutdown(void)
{
    for (int i = 0; i < G.n_te; i++)
        if (TE(i)->live && G.be.tex_free) G.be.tex_free(G.be.user, TE(i)->tex.handle);
    if (G.white.handle && G.be.tex_free) G.be.tex_free(G.be.user, G.white.handle);
    for (int i = 0; i < BAKE_SLOTS; i++) if (G.bake[i].tex.handle && G.be.tex_free) G.be.tex_free(G.be.user, G.bake[i].tex.handle);
    for (int i = 0; i < G.n_efb; i++) { if (G.efb[i].tex.handle && G.be.tex_free) G.be.tex_free(G.be.user, G.efb[i].tex.handle); if (G.efb[i].other.handle && G.be.tex_free) G.be.tex_free(G.be.user, G.efb[i].other.handle); }
    for (int i = 0; i < SOLIDS; i++) if (G.solid[i].tex.handle && G.be.tex_free) G.be.tex_free(G.be.user, G.solid[i].tex.handle);
    skip_reset();
    for (int i = 0; i < 1024; i++) free(G.tlut[i].data);
    for (int i = 0; i < G.n_te; i += TE_BLOCK) free(G.te[i / TE_BLOCK]);
    free(G.te); free(G.carry); free(G.tv); free(G.idx); free(G.lin);
    free(g_vc.ent); memset(&g_vc, 0, sizeof g_vc);
    rec_end(); free(g_rec.b); free(g_rec.at); free(g_rec.old); memset(&g_rec, 0, sizeof g_rec);
    memset(&G, 0, sizeof G);
}

void wii_gx_print_stats(void* file)
{
    FILE* f = (FILE*)file;
    const WiiGxStats* s = &G.stats;
    fprintf(f, "GX backend: %llu frames (%llu drawn), %llu draws, %llu triangles, %llu vertices; textures %llu decoded "
               "(%.1f MB), %llu cache hits, %.1f MB hashed, cache %.1f MB (budget %.1f, %llu allocations failed); unknown opcode stops %u (%llu bytes dropped), display lists that do not parse %llu; EFB->texture copies %llu (%.1f MB held); indirect stages baked %llu (%llu cached, %.1f MB)\n",
            (unsigned long long)s->frames, (unsigned long long)s->frames_drawn, (unsigned long long)s->draws,
            (unsigned long long)s->tris, (unsigned long long)s->verts, (unsigned long long)s->tex_decoded,
            s->tex_bytes_decoded / 1048576.0, (unsigned long long)s->tex_hits, s->tex_hashed_bytes / 1048576.0,
            G.tex_bytes / 1048576.0, G.tex_budget / 1048576.0, (unsigned long long)s->tex_alloc_failed, s->bad_opcode, (unsigned long long)s->bytes_dropped, (unsigned long long)s->dl_unparsed,
            (unsigned long long)s->efb_copies, s->efb_tex_bytes / 1048576.0,
            (unsigned long long)s->ind_baked, (unsigned long long)s->ind_bake_hits, s->ind_bake_bytes / 1048576.0);
    fprintf(f, "  TEV map cache: %llu hits, %llu misses\n", (unsigned long long)g_tevc_hits, (unsigned long long)g_tevc_misses);
    fprintf(f, "  states: %llu made for %llu runs, TEV map kept in %llu; vertex plans %llu built, %llu found again; %llu compared with a fresh one, %llu of them out of date\n",
            (unsigned long long)G.stats.state_updates, (unsigned long long)G.stats.prof_draws, (unsigned long long)G.stats.tev_kept,
            (unsigned long long)G.stats.plan_builds, (unsigned long long)G.stats.plan_hits,
            (unsigned long long)G.stats.state_checks, (unsigned long long)G.stats.state_stale);
    if (s->tex_decoded) {
        static const char* const nm[WII_PICA_TEX_FORMATS] = {"RGBA8", "RGB8", "RGBA5551", "RGB565", "RGBA4", "LA8", "HILO8",
                                                              "L8", "A8", "LA4", "L4", "A4", "ETC1", "ETC1A4"};
        fprintf(f, "  textures decoded by PICA format:");
        for (int i = 0; i < WII_PICA_TEX_FORMATS; i++) if (s->tex_pica_fmt[i]) fprintf(f, " %s %llu", nm[i], (unsigned long long)s->tex_pica_fmt[i]);
        fprintf(f, "; with smaller levels %llu\n", (unsigned long long)s->tex_mips);
    }
    if (g_xfp[0]) fprintf(f, "  XF vertices %llu: pos mtx idx %.1f%%, tex mtx idx %.1f%%, lit %.1f%%, dual texgen %.1f%%, "
                             "texgen from pos/nrm %.1f%%, perspective %.1f%%, 2+ units %.1f%%, texgen from color %.1f%%\n",
                          (unsigned long long)g_xfp[0], 100.0 * g_xfp[1] / g_xfp[0], 100.0 * g_xfp[2] / g_xfp[0],
                          100.0 * g_xfp[3] / g_xfp[0], 100.0 * g_xfp[4] / g_xfp[0], 100.0 * g_xfp[5] / g_xfp[0],
                          100.0 * g_xfp[6] / g_xfp[0], 100.0 * g_xfp[7] / g_xfp[0], 100.0 * g_xfp[8] / g_xfp[0]);
    fprintf(f, "  matrix values NaN or infinite, taken as 0: %llu\n", (unsigned long long)G.stats.xf_nonfinite);
    if (G.stats.vtx_fast + G.stats.vtx_ref)
        fprintf(f, "  vertex path: %llu fast, %llu reference (%.1f%% fast%s), %llu plans built (%.3f per draw)\n",
                (unsigned long long)G.stats.vtx_fast, (unsigned long long)G.stats.vtx_ref,
                100.0 * G.stats.vtx_fast / (G.stats.vtx_fast + G.stats.vtx_ref), wii_gx_opt_fast_vtx ? "" : ", fast path off",
                (unsigned long long)G.stats.plan_builds, G.stats.draws ? (double)G.stats.plan_builds / G.stats.draws : 0.0);
    if (G.stats.xf_draws || G.stats.xf_fallback || G.stats.xf_dropped)
        fprintf(f, "  GPU transform: %llu vertices in %llu runs (%.1f%% of all vertices), %llu runs dropped (no room), "
                   "%llu runs it could not take\n", (unsigned long long)G.stats.vtx_xf, (unsigned long long)G.stats.xf_draws,
                G.stats.verts ? 100.0 * G.stats.vtx_xf / G.stats.verts : 0.0, (unsigned long long)G.stats.xf_dropped,
                (unsigned long long)G.stats.xf_fallback);
    if (G.stats.vc_pool_bytes)
        fprintf(f, "  vertex cache: %llu runs / %llu vertices drawn from it (%.1f%% of all vertices), %llu converted into it, %llu reported changed; "
                   "%llu compared, %llu of them changed WITHOUT a report; pool %.2f of %.2f MB, emptied %llu times, no room %llu times\n",
                (unsigned long long)G.stats.vc_hits, (unsigned long long)G.stats.vc_hit_verts, G.stats.verts ? 100.0 * G.stats.vc_hit_verts / G.stats.verts : 0.0,
                (unsigned long long)G.stats.vc_fills, (unsigned long long)G.stats.vc_changed, (unsigned long long)G.stats.vc_checks,
                (unsigned long long)G.stats.vc_stale, G.stats.vc_pool_used / 1048576.0, G.stats.vc_pool_bytes / 1048576.0,
                (unsigned long long)G.stats.vc_resets, (unsigned long long)G.stats.vc_full);
    if (G.stats.tex_quiet + G.stats.tex_checks) {
        fprintf(f, "  texture checks: %llu skipped (no report), %llu hashed all the same, %llu of them changed WITHOUT a report",
                (unsigned long long)G.stats.tex_quiet, (unsigned long long)G.stats.tex_checks, (unsigned long long)G.stats.tex_stale);
        for (unsigned k = 0; k < 4 && k < G.stats.tex_stale; k++) fprintf(f, "%s 0x%08X %ux%u format %u in frame %u", k ? "," : ", the last ones:", G.stats.stale[k].addr, G.stats.stale[k].w, G.stats.stale[k].h, G.stats.stale[k].fmt, G.stats.stale[k].frame);
        fprintf(f, "\n");
    }
    if (wii_gx_opt_vtx_check)
        fprintf(f, "  vertex check: %llu vertices differ from the reference, %llu draws with a stale plan\n",
                (unsigned long long)G.stats.vtx_check_bad, (unsigned long long)G.stats.plan_stale);
    for (int i = 0; i < WII_GX_APPROX_COUNT; i++)
        if (s->approx[i]) fprintf(f, "  approximated: %s x%llu\n", wii_gx_approx_names[i], (unsigned long long)s->approx[i]);
    if (s->redone + s->redo_failed)
        fprintf(f, "  left-out frames drawn after all for a picture the game takes once: %llu, failed %llu; commands kept at most %.0f KB\n",
                (unsigned long long)s->redone, (unsigned long long)s->redo_failed, (double)s->redo_bytes / 1024.0);
    if (s->game_left)
        fprintf(f, "  pictures the game left out itself: %llu, told too late: %llu\n", (unsigned long long)s->game_left, (unsigned long long)s->game_left_late);
    if (s->tile_blits)
        fprintf(f, "  moving tiles: %llu put into sheets, %llu of them new, %llu rendered pictures kept\n", (unsigned long long)s->tile_blits, (unsigned long long)s->tile_writes, (unsigned long long)s->tiles_taken);
    if (wii_gx_opt_skip)
        fprintf(f, "  not drawn because nothing changes: %llu runs, %llu copies of one colour, %llu copies as before, %llu clears; %llu copies of a part, %llu runs cut to it; of %llu runs beside the picture %llu drawn\n",
                (unsigned long long)s->dead_draws, (unsigned long long)s->copies_flat, (unsigned long long)s->copies_same, (unsigned long long)s->clears_saved, (unsigned long long)s->copies_part, (unsigned long long)s->runs_cut,
                (unsigned long long)s->held_draws, (unsigned long long)s->held_drawn);
    if (s->copies_lost)
        fprintf(f, "  pictures lost with a left-out frame: %llu, the last one 0x%08X %ux%u in frame %u\n", (unsigned long long)s->copies_lost,
                s->lost_last[0], s->lost_last[1] >> 16, s->lost_last[1] & 0xFFFF, s->lost_last[2]);
}

/* ---------------------------------------------------------------- texture cache */
static unsigned tex_bucket(uint32_t addr, uint32_t w, uint32_t h, uint32_t fmt)
{
    return (unsigned)(((addr >> 5) * 2654435761u) ^ (w * 31 + h * 17 + fmt)) & (TEX_BUCKETS - 1);
}

static unsigned pot(unsigned v) { unsigned p = 8; while (p < v) p <<= 1; return p; }

/* Evicts least recently used textures (never one used this frame) until tex_bytes + need fits the budget. */
static void tex_evict(size_t need)
{
    while (G.tex_bytes + need > G.tex_budget) {
        int victim = -1; uint64_t oldest = ~0ull;
        for (int i = 0; i < G.n_te; i++)
            if (TE(i)->live && TE(i)->used_frame < G.stats.frames && TE(i)->used_frame < oldest) { oldest = TE(i)->used_frame; victim = i; }
        if (victim < 0) return;                  /* all used this frame: over budget for now */
        TexEntry* e = TE(victim);
        const unsigned b = tex_bucket(e->addr, e->w, e->h, e->fmt);
        for (int* p = &G.bucket[b]; *p >= 0; p = &TE(*p)->next) if (*p == victim) { *p = e->next; break; }
        if (e->tex.handle && G.be.tex_free) G.be.tex_free(G.be.user, e->tex.handle);   /* NULL: its allocation failed */
        G.tex_bytes -= e->bytes;
        e->live = 0; e->next = G.free_te; G.free_te = victim;
    }
}

static const WiiGxTex* tex_timed(uint64_t t0, const WiiGxTex* r)
{
    if (wii_gx_clock) { const uint64_t dt = wii_gx_clock() - t0; G.stats.prof_raw[WII_GX_PROF_TEXTURE] += dt; g_prof_tex_total += dt; }
    return r;
}

/* alpha compare BP 0xF3: ref0 0-7, ref1 8-15, comp0 16-18, comp1 19-21, logic 22-23 (AND OR XOR XNOR) as one compare: its GX
 * function (7: always) and reference; ALPHA_APPROX: two compares that one cannot do */
#define ALPHA_APPROX 8u
static unsigned alpha_test(uint32_t ac, unsigned* ref)
{
    const unsigned c0 = (ac >> 16) & 7, c1 = (ac >> 19) & 7, lg = (ac >> 22) & 3, r0 = ac & 0xFF, r1 = (ac >> 8) & 0xFF;
    *ref = 0;
    if (lg == 0) {                                            /* AND */
        if (c0 == 0 || c1 == 0) return 0;
        if (c0 == 7) { *ref = r1; return c1; }
        *ref = r0; return c1 == 7 ? c0 : c0 | ALPHA_APPROX;
    }
    if (lg == 1) {                                            /* OR */
        if (c0 == 7 || c1 == 7) return 7;
        if (c0 == 0) { *ref = r1; return c1; }
        *ref = r0; return c1 == 0 ? c0 : c0 | ALPHA_APPROX;
    }
    *ref = r0; return c0 == 7 && c1 == 7 ? c0 : c0 | ALPHA_APPROX;
}
/* wii_gx_small_ok for a texture with mode register m0 in the state of the registers; seam: its seams (WiiGxTex). *bad: the axes whose seam
 * alone forbids it (1 s, 2 t) */
static int small_ok(const uint32_t* bp, uint32_t m0, unsigned seam, unsigned* bad)
{
    unsigned ref, wraps = 0;                     /* the axes that repeat; 3: as clamp (update_state) */
    for (unsigned a = 0; a < 2; a++) if ((m0 >> 2 * a & 3) == 1 || ((m0 >> 2 * a & 3) == 2 && !wii_gx_opt_seams)) wraps |= 1u << a;
    if (!wii_gx_opt_seams) seam = 3;
    else if ((bp[0x41] & 1) && ((bp[0x41] >> 11 & 1) || (bp[0x41] >> 8 & 7) != 4)) seam >>= WII_GX_SEAM_ANY;       /* what is added is not taken times alpha */
    const int linear = (int)(m0 >> 4 & 1), z = (int)(bp[0x40] & 1), cut = (bp[0x41] & 1) || (alpha_test(bp[0xF3], &ref) & 7) != 7;
    const int ok = wii_gx_small_ok(linear, z, cut, !(wraps & seam));
    if (bad) *bad = !ok && wii_gx_opt_seams && linear && z ? wraps & seam : 0;
    return ok;
}

static void held_draw_all(void);
static void held_draw_with(const WiiGxTex* t);
/* The backend may still draw the frame before this one (wii_gx.h frame_begin): what either of the two read (used: the guest frame of its
 * last use) must stay as it is, a change goes into memory of its own. */
static inline int in_use(uint32_t used) { return (int32_t)(used - G.drawn_prev) >= 0; }
/* a texture of one colour */
static const WiiGxTex* solid_tex(const uint8_t c[4])
{
    int v = 0;
    for (int i = 0; i < SOLIDS; i++) {
        if (G.solid[i].tex.id && !memcmp(G.solid[i].tex.avg, c, 4)) { G.solid[i].used = (uint32_t)G.stats.frames; return &G.solid[i].tex; }
        if (!G.solid[i].tex.id || (G.solid[v].tex.id && (int32_t)(G.solid[i].used - G.solid[v].used) < 0)) v = i;
    }
    if (G.solid[v].tex.id && G.solid[v].used == (uint32_t)G.stats.frames) held_draw_all();    /* a held run may use it */
    WiiGxTex* t = &G.solid[v].tex;
    if (t->handle && G.be.tex_free) G.be.tex_free(G.be.user, t->handle);
    memset(t, 0, sizeof *t);
    t->w = t->h = t->iw = t->ih = 8; t->fmt = WII_PICA_TEX_RGBA8;
    if (G.be.tex_alloc) t->handle = G.be.tex_alloc(G.be.user, 8, 8, WII_PICA_TEX_RGBA8, &t->data);
    if (!t->data) return &G.white;
    for (int i = 0; i < 64; i++) for (int k = 0; k < 4; k++) t->data[4 * i + k] = c[3 - k];
    if (G.be.tex_upload) G.be.tex_upload(G.be.user, t->handle);
    memcpy(t->avg, c, 4); t->avg_known = 1; t->flat = 1;
    t->id = 0x51D0000100000000ull | (uint64_t)c[0] << 24 | (uint64_t)c[1] << 16 | (uint64_t)c[2] << 8 | c[3];
    G.solid[v].used = (uint32_t)G.stats.frames;
    return t;
}
static inline unsigned efb_bit(uint32_t addr) { return (addr & 0x3FFFFFFF) * 2654435761u >> 24; }
static int tile_fmt_ok(unsigned f);
static inline uint64_t mix64(uint64_t h, uint64_t v);
static int tiles_in(uint32_t sheet);
static void tiles_again(TexEntry* e);
static struct EfbTex* efb_entry(uint32_t d);
static const WiiGxTex* texture(unsigned mapi, uint32_t* mode0)
{
    G.tex_key = 0;
    const uint32_t* bp = G.bp;
    uint32_t m0, im0, im3, tl;
    if (mapi < 4) { m0 = bp[0x80 + mapi]; im0 = bp[0x88 + mapi]; im3 = bp[0x94 + mapi]; tl = bp[0x98 + mapi]; }
    else { const unsigned j = mapi - 4; m0 = bp[0xA0 + j]; im0 = bp[0xA8 + j]; im3 = bp[0xB4 + j]; tl = bp[0xB8 + j]; }
    *mode0 = m0;
    const uint32_t w = (im0 & 0x3FF) + 1, h = ((im0 >> 10) & 0x3FF) + 1, fmt = (im0 >> 20) & 15;
    const uint32_t addr = (im3 & 0xFFFFFF) << 5;
    if (G.efb_filter[efb_bit(addr) >> 5] >> (efb_bit(addr) & 31) & 1)
    for (int i = 0; i < G.n_efb; i++)            /* an EFB copy wins over RAM, whatever the format (gx_render) */
        if (G.efb[i].addr == (addr & 0x3FFFFFFF)) {
            G.efb[i].used = (uint32_t)G.stats.frames;
            const WiiGxTex* t = G.efb[i].is_flat ? solid_tex(G.efb[i].flat) : G.efb[i].tex.data || G.efb[i].tex.handle ? &G.efb[i].tex : &G.white;
            G.tex_key = t->id ? t->id : (G.stats.efb_copies + 1) * 0x9E3779B97F4A7C15ull ^ addr;
            return t;
        }
    const int pal_fmt = fmt == 8 || fmt == 9 || fmt == 10;
    const uint32_t tlk = pal_fmt ? tl : 0;
    const size_t nbytes = wii_gx_texture_bytes(fmt, w, h);
    wii_gx_ram_kind = WII_GX_RAM_TEXTURE;
    const uint8_t* src = nbytes ? ram_ptr(addr, (uint32_t)nbytes) : NULL;
    if (!src) { G.stats.approx[WII_GX_APPROX_TEX_FORMAT]++; return &G.white; }
    const unsigned b = tex_bucket(addr, w, h, fmt);
    TexEntry* e = NULL;
    for (int i = G.bucket[b]; i >= 0; i = TE(i)->next) {
        TexEntry* c = TE(i);
        if (c->addr == addr && c->w == w && c->h == h && c->fmt == fmt && c->tlut == tlk) { e = c; break; }
    }
    const uint64_t th = pal_fmt ? G.tlut[tl & 0x3FF].hash : 0;
    /* an entry without storage (its allocation failed) is never a hit: decoded and allocated again (run 12: glyph
       sheets that failed once were drawn white for good) */
    /* smaller levels: made when a draw that may read them first uses the texture. For every texture they cost a third more memory:
       the cache overflowed (CIA 39 test build: 2954 textures decoded where 414 did) */
    const int small = G.be.tex_alloc_mips && e && (e->tex.want_small || small_ok(bp, m0, e->tex.seam, NULL));
    if (e && ((!e->tex.handle && G.be.tex_alloc) || (small && e->tex.levels < wii_gx_mip_levels(e->tex.w, e->tex.h))))
        e->hash = e->samp = 0, e->checked_frame = 0, e->gen_ok = 0;
    if (e && e->checked_frame == G.stats.frames + 1) { e->used_frame = G.stats.frames; G.stats.tex_hits++; G.tex_key = e->hash ^ e->tlut_hash ^ ((uint64_t)addr << 20) ^ fmt; return &e->tex; }
    const uint64_t t0 = wii_gx_clock ? wii_gx_clock() : 0;   /* timed from here (once per texture and frame) */
    const uint32_t gen = wii_gx_ram_reported ? page_gen(addr, (uint32_t)nbytes) : 0;
    const int quiet = wii_gx_ram_reported && e && e->gen_ok && e->gen == gen;   /* nothing written there since the last full hash */
    if (quiet && e->tlut_hash == th && !wii_gx_opt_vc_check &&
        (G.stats.frames - e->full_frame < WII_GX_VC_RECHECK || hash_step(e, src, nbytes, 0, gen))) {
        e->checked_frame = G.stats.frames + 1; e->used_frame = G.stats.frames; G.stats.tex_hits++; G.stats.tex_quiet++;
        G.tex_key = e->hash ^ e->tlut_hash ^ ((uint64_t)addr << 20) ^ fmt; return tex_timed(t0, &e->tex);
    }
    const int sampled = nbytes >= 16 * TEX_SAMPLE_WORDS;   /* small ones: the full hash is as cheap */
    const uint64_t smp = sampled ? hash_sample(src, nbytes) : 0;
    const int full = quiet || (wii_gx_ram_reported && e && e->gen_ok && e->idle_reports < TEX_IDLE_REPORTS);
    if (e && !full && sampled && e->samp == smp && e->tlut_hash == th &&
        (G.stats.frames - e->full_frame < TEX_FULL_EVERY || hash_step(e, src, nbytes, 1, gen))) {
        e->checked_frame = G.stats.frames + 1; e->used_frame = G.stats.frames; G.stats.tex_hits++;
        G.tex_key = e->hash ^ e->tlut_hash ^ ((uint64_t)addr << 20) ^ fmt; return tex_timed(t0, &e->tex);
    }
    const uint64_t hsh = hash_bytes(src, nbytes);
    G.stats.tex_hashed_bytes += nbytes;
    if (quiet) {
        G.stats.tex_checks++;
        if (e->hash != hsh) {
            const unsigned k = G.stats.tex_stale & 3;
            G.stats.stale[k].addr = addr; G.stats.stale[k].frame = (uint32_t)G.stats.frames; G.stats.stale[k].w = (uint16_t)w; G.stats.stale[k].h = (uint16_t)h; G.stats.stale[k].fmt = (uint16_t)fmt;
            if (++G.stats.tex_stale <= 8) fprintf(stderr, "wii_gx: texture 0x%08X %ux%u format %u changed without a report\n", addr, w, h, fmt);
        }
    }
    else if (e && e->gen_ok) { if (e->hash != hsh) e->idle_reports = 0; else if (e->idle_reports < TEX_IDLE_REPORTS) e->idle_reports++; }
    if (e) { e->ck_at = 0; e->samp = smp; e->full_frame = G.stats.frames; e->gen = gen; e->gen_ok = wii_gx_ram_reported != 0; }
    if (e && e->hash == hsh && e->tlut_hash == th) {
        e->checked_frame = G.stats.frames + 1; e->used_frame = G.stats.frames; G.stats.tex_hits++;
        G.tex_key = e->hash ^ e->tlut_hash ^ ((uint64_t)addr << 20) ^ fmt; return tex_timed(t0, &e->tex);
    }
    /* decode */
    static uint8_t pal[16384][4] __attribute__((aligned(4)));
    if (pal_fmt) {
        const unsigned n = G.tlut[tl & 0x3FF].len / 2, pf = (tl >> 10) & 3, max = fmt == 10 ? 16384 : 256;
        memset(pal, 0, (size_t)max * 4);
        for (unsigned i = 0; i < n && i < max; i++) wii_gx_pal_entry(be16(G.tlut[tl & 0x3FF].data + 2 * i), pf, pal[i]);
    }
    G.lin = grow(G.lin, &G.lin_cap, (size_t)w * h * 4, 1);
    if (!wii_gx_decode_fast(src, fmt, w, h, pal_fmt ? (const uint8_t (*)[4])pal : NULL, G.lin)) {
        G.stats.approx[WII_GX_APPROX_TEX_FORMAT]++; return tex_timed(t0, &G.white);
    }
    const unsigned tw = pot(w), th2 = pot(h);
    if (tw > 1024 || th2 > 1024) { G.stats.approx[WII_GX_APPROX_TEX_FORMAT]++; return tex_timed(t0, &G.white); }
    uint8_t avg[4];
    const int tiles = w == 1024 && fmt == 5 && tiles_in(addr);
    unsigned pf = wii_gx_pick_fast(G.lin, (size_t)w * h, avg);           /* the mean: stands in when no unit is left */
    if (tiles && !tile_fmt_ok(pf)) pf = WII_PICA_TEX_RGBA8;
    const unsigned lmax = wii_gx_mip_levels(tw, th2);
    const unsigned seam = !lmax ? 0 : tiles ? 15u : wii_gx_seams(G.lin, w, h);         /* (a sheet's tiles change without this) */
    const unsigned lv = G.be.tex_alloc_mips && ((e && (e->tex.levels || e->tex.want_small)) || small_ok(bp, m0, seam, NULL)) ? lmax : 0;
    const size_t pbytes = wii_gx_mip_bytes(pf, tw, th2, lv);
    if (!e) {
        int idx;
        if (G.free_te >= 0) { idx = G.free_te; G.free_te = TE(idx)->next; }
        else {
            if (G.n_te % TE_BLOCK == 0) {
                G.te = grow(G.te, &G.cap_te, (size_t)(G.n_te / TE_BLOCK) + 1, sizeof *G.te);
                if (!(G.te[G.n_te / TE_BLOCK] = calloc(TE_BLOCK, sizeof(TexEntry)))) { fprintf(stderr, "wii_gx: out of memory (texture list)\n"); abort(); }
            }
            idx = G.n_te++;
        }
        e = TE(idx);
        memset(e, 0, sizeof *e);
        e->addr = addr; e->w = w; e->h = h; e->fmt = fmt; e->tlut = tlk; e->live = 1;
        e->next = G.bucket[b]; G.bucket[b] = idx;
    }
    const int fresh = e->tex.handle && in_use((uint32_t)e->used_frame);      /* the GPU may still read the old texels */
    e->used_frame = G.stats.frames;              /* tex_evict below must not pick this entry */
    if (!e->tex.handle || fresh || e->tex.w != tw || e->tex.h != th2 || e->tex.fmt != pf || e->tex.levels != lv) {
        if (e->tex.handle && G.be.tex_free) { G.be.tex_free(G.be.user, e->tex.handle); G.tex_bytes -= e->bytes; }
        e->tex.handle = NULL; e->tex.data = NULL;
        tex_evict(pbytes);                       /* make room first */
        if (lv) e->tex.handle = G.be.tex_alloc_mips(G.be.user, tw, th2, pf, lv, &e->tex.data);
        else if (G.be.tex_alloc) e->tex.handle = G.be.tex_alloc(G.be.user, tw, th2, pf, &e->tex.data);
        if (!e->tex.handle && G.be.tex_alloc) {   /* out of backend memory below the budget: shrink the cache by this
                                                     much more (backends may free late), retried next frame */
            e->tex.data = NULL; G.stats.tex_alloc_failed++;
            const size_t keep = G.tex_budget;
            G.tex_budget = G.tex_bytes > pbytes ? G.tex_bytes - pbytes : 0;
            tex_evict(0);
            G.tex_budget = keep;
        }
        e->tex.w = tw; e->tex.h = th2; e->tex.fmt = (uint8_t)pf; e->tex.levels = (uint8_t)lv;
        e->bytes = e->tex.handle ? pbytes : 0;   /* the budget counts storage actually held */
        G.tex_bytes += e->bytes;
    }
    e->tex.iw = w; e->tex.ih = h; e->tex.seam = (uint8_t)seam;
    if (e->tex.data) {
        wii_gx_tile_fast(G.lin, w, h, e->tex.data, tw, th2, pf);
        if (lv) { wii_gx_tile_mips_fast(G.lin, w, h, e->tex.data, tw, th2, pf, lv); G.stats.tex_mips++; }      /* G.lin is used up */
    }
    memcpy(e->tex.avg, avg, 4); e->tex.avg_known = 1;
    e->tex.id = (hsh ^ th * 0x9E3779B97F4A7C15ull ^ (uint64_t)w << 40 ^ (uint64_t)h << 20 ^ fmt) | 1u;
    if (tiles) tiles_again(e);
    G.stats.tex_pica_fmt[pf]++;
    if (G.be.tex_upload && e->tex.handle) G.be.tex_upload(G.be.user, e->tex.handle);
    e->hash = hsh; e->tlut_hash = th; e->samp = smp; e->full_frame = G.stats.frames; e->gen = gen; e->gen_ok = wii_gx_ram_reported != 0;
    e->checked_frame = G.stats.frames + 1; e->used_frame = G.stats.frames;
    G.stats.tex_decoded++; G.stats.tex_bytes_decoded += nbytes;
    tex_evict(0);
    G.tex_key = e->tex.data ? e->hash ^ e->tlut_hash ^ ((uint64_t)addr << 20) ^ fmt : 0;
    return tex_timed(t0, e->tex.data ? &e->tex : &G.white);
}

#include "wii_gx_tiles.h"

/* ---------------------------------------------------------------- pixel state */
static uint8_t gx_cmp_to_pica(unsigned f)
{
    static const uint8_t t[8] = {PICA_NEVER, PICA_LESS, PICA_EQUAL, PICA_LEQUAL, PICA_GREATER, PICA_NOTEQUAL, PICA_GEQUAL, PICA_ALWAYS};
    return t[f & 7];
}

/* ---------------------------------------------------------------- indirect texturing, baked
 * The PICA has no indirect texturing. A GX stage whose regular coordinate is wrapped to 0 (IND_CMD sw = tw = 6),
 * with a static matrix (or none), 8-bit indirect format, no alpha bump and no fb accumulation samples its texture
 * at an offset that depends only on the indirect texel I: texel = tex(wrap(floor(M (I - bias) / 128))) (gx_render.py
 * indirect_coord, in 1/128 texel units). So the stage reads a function B of the indirect texel, which we compute
 * once per indirect texel (B has the indirect texture's size) and sample at the indirect coordinate with the
 * indirect texture's wrap mode: with nearest sampling the same texel gx_render.py picks. Cached by content key.
 * NSMBW uses this for its light maps (a normal map and a 64x4 intensity ramp per light). Other indirect uses
 * (distortion: regular coordinate kept) are not bakeable and stay approximated. */
static unsigned wrap_i(long i, unsigned n, unsigned mode)
{
    const long N = (long)n;
    if (mode == 1) return (unsigned)(((i % N) + N) % N);
    if (mode == 2) { const long q = ((i % (2 * N)) + 2 * N) % (2 * N); return (unsigned)(q < N ? q : 2 * N - 1 - q); }
    return (unsigned)(i < 0 ? 0 : i >= N ? N - 1 : i);
}

static const WiiGxTex* bake_indirect(const WiiGxTex* ind, uint64_t ind_key, const WiiGxTex* tex, uint64_t tex_key,
                                     uint32_t tex_mode0, uint32_t cmd, const uint32_t mtx[3])
{
    if (!ind || !ind->data || !tex || !tex->data || !ind_key || !tex_key) return NULL;
    uint64_t key = ind_key * 0x100000001B3ull ^ tex_key;
    key = (key ^ (cmd & 0x1E70)) * 0x100000001B3ull ^ (tex_mode0 & 15);
    for (int i = 0; i < 3; i++) key = (key ^ mtx[i]) * 0x100000001B3ull;
    key ^= (uint64_t)ind->iw << 48 ^ (uint64_t)tex->iw << 32;
    if (!key) key = 1;
    int slot = -1, victim = 0;
    for (int i = 0; i < BAKE_SLOTS; i++) {
        if (G.bake[i].key == key) { slot = i; break; }
        if (G.bake[i].used_frame < G.bake[victim].used_frame) victim = i;
    }
    if (slot >= 0) { G.bake[slot].used_frame = G.stats.frames + 1; G.stats.ind_bake_hits++; return &G.bake[slot].tex; }
    if (G.bake[victim].key && G.bake[victim].used_frame == G.stats.frames + 1) held_draw_all();       /* a held run may use it */
    WiiGxTex* t = &G.bake[victim].tex;
    if (!t->handle || t->w != ind->w || t->h != ind->h || in_use((uint32_t)G.bake[victim].used_frame - 1u)) {
        if (t->handle && G.be.tex_free) { G.be.tex_free(G.be.user, t->handle); G.stats.ind_bake_bytes -= (uint64_t)t->w * t->h * 4; }
        t->handle = NULL; t->data = NULL; t->fmt = WII_PICA_TEX_RGBA8;
        if (G.be.tex_alloc) t->handle = G.be.tex_alloc(G.be.user, ind->w, ind->h, WII_PICA_TEX_RGBA8, &t->data);
        t->w = ind->w; t->h = ind->h;
        if (t->handle) G.stats.ind_bake_bytes += (uint64_t)t->w * t->h * 4;
    }
    G.bake[victim].key = 0;
    if (!t->handle || !t->data) return NULL;
    t->iw = ind->iw; t->ih = ind->ih;
    memset(t->avg, 255, 4);
    /* IND_CMD: bias 4-6 (s, t, u), mid 9-12; matrix BP 0x06+3i: ma|mb<<11|s0<<22, mc|md<<11|s1<<22, me|mf<<11|s2<<22 */
    const unsigned bias = (cmd >> 4) & 7, mid = (cmd >> 9) & 15;
    double m[2][3] = {{0, 0, 0}, {0, 0, 0}}, scale = 0;
    if (mid >= 1 && mid <= 3) {
        m[0][0] = s11(mtx[0]); m[1][0] = s11(mtx[0] >> 11); m[0][1] = s11(mtx[1]); m[1][1] = s11(mtx[1] >> 11);
        m[0][2] = s11(mtx[2]); m[1][2] = s11(mtx[2] >> 11);
        const unsigned sc = ((mtx[0] >> 22) & 3) | (((mtx[1] >> 22) & 3) << 2) | (((mtx[2] >> 22) & 3) << 4);
        scale = ldexp(1.0 / 8.0, (int)sc - 17);
    }
    G.lin = grow(G.lin, &G.lin_cap, (size_t)t->iw * t->ih * 4, 1);
    for (unsigned y = 0; y < t->ih; y++)
    for (unsigned x = 0; x < t->iw; x++) {
        uint8_t p[4];
        wii_gx_texel(ind, x, y, p);
        double v[3] = { p[3], p[2], p[1] };                                           /* (s, t, u) = (A, B, G) */
        for (int k = 0; k < 3; k++) if ((bias >> k) & 1) v[k] -= 128;
        const double trx = (m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2]) * scale;
        const double trY = (m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2]) * scale;
        const unsigned tx = wrap_i((long)floor(trx / 128.0), tex->iw, tex_mode0 & 3);
        const unsigned ty = wrap_i((long)floor(trY / 128.0), tex->ih, (tex_mode0 >> 2) & 3);
        wii_gx_texel(tex, tx, ty, G.lin + ((size_t)y * t->iw + x) * 4);
    }
    wii_gx_tile_rgba8(G.lin, t->iw, t->ih, t->data, t->w, t->h);
    if (G.be.tex_upload) G.be.tex_upload(G.be.user, t->handle);
    G.bake[victim].key = key; t->id = key; G.bake[victim].used_frame = G.stats.frames + 1;
    G.stats.ind_baked++;
    return t;
}

/* Fills stage_tex (0xFF = the stage's own pair) and G.stage_bake for the stages that read an indirect coordinate.
 * Returns 1 if every such stage was baked. */
static int plan_indirect(unsigned ntexgen, uint8_t stage_tex[16][2])
{
    const uint32_t* bp = G.bp;
    memset(stage_tex, 0xFF, 16 * 2);
    const unsigned ns = ((bp[0x00] >> 10) & 15) + 1, nind = (bp[0x00] >> 16) & 7;
    int all = 1;
    for (unsigned s = 0; s < ns; s++) {
        const uint32_t order = bp[0x28 + s / 2] >> (12 * (s & 1)), cmd = bp[0x10 + s];
        const unsigned texmap = order & 7, texcoord = (order >> 3) & 7, texen = (order >> 6) & 1;
        if (!texen || texcoord >= ntexgen || !cmd) continue;
        const unsigned bt = cmd & 3, fmt = (cmd >> 2) & 3, bs = (cmd >> 7) & 3, mid = (cmd >> 9) & 15;
        const unsigned sw = (cmd >> 13) & 7, tw = (cmd >> 16) & 7, fb = (cmd >> 20) & 1;
        const uint32_t ref = bp[0x27] >> (6 * bt), ssr = bp[0x25 + bt / 2] >> (8 * (bt & 1));
        const unsigned bi = ref & 7, bc = (ref >> 3) & 7;
        if (bt >= nind || bc >= ntexgen || fmt || bs || fb || sw != 6 || tw != 6 || mid > 3) { all = 0; continue; }
        uint32_t m0 = 0, im0 = 0;
        const WiiGxTex* ind = texture(bi, &im0);
        const uint64_t ik = G.tex_key;
        const WiiGxTex* tex = texture(texmap, &m0);
        const uint64_t tk = G.tex_key;
        const uint32_t zero[3] = {0, 0, 0};
        const WiiGxTex* b = bake_indirect(ind, ik, tex, tk, m0, cmd, mid ? &bp[0x06 + 3 * (mid - 1)] : zero);
        if (!b) { all = 0; continue; }
        G.stage_bake[s].tex = b;
        G.stage_bake[s].wrap_s = (uint8_t)(im0 & 3); G.stage_bake[s].wrap_t = (uint8_t)((im0 >> 2) & 3);
        G.stage_bake[s].linear = (uint8_t)((im0 >> 4) & 1);
        G.stage_bake[s].div_s = ldexpf(1.0f, -(int)(ssr & 15)); G.stage_bake[s].div_t = ldexpf(1.0f, -(int)((ssr >> 4) & 15));
        stage_tex[s][0] = (uint8_t)(8 + s); stage_tex[s][1] = (uint8_t)bc;
    }
    return all;
}

/* wii_gx_tev_map results by input. Its inputs (the BP registers it reads: 0x00, 0x28-0x2F, 0xC0-0xDF, 0xE0-0xE7,
 * 0xF6-0xFD; kregs, ntexgen, the extra) form the key, compared in full. It was ~28% of wii_gx.c's CPU in 1-1. */
typedef struct {
    uint32_t genmode, order[8], env[32 + 8], ksel[8], kregs[8], ntexgen;       /* env: 0xC0-0xE7 */
    uint32_t stage_tex[8], tex_avg[8], known;    /* known: avg_known | ind_done << 8 */
} TevKey;
typedef struct {
    TevKey key;
    int valid, approximated;                     /* approximated: approx[] is not all 0 */
    WiiPicaState st;
    WiiGxTevMap map;
    uint64_t name;                               /* hash of the stages in st */
    uint64_t approx[WII_GX_APPROX_COUNT];
} TevCacheEnt;
#define TEV_CACHE 256
static TevCacheEnt g_tevc[TEV_CACHE];
#define BP_GEN_CULL 0xC000u                      /* BP 0x00: the cull mode */
static uint64_t g_tev_name;                      /* that of the stages in G.st */
static int g_tev_fresh;                          /* state_check: do not look the map up, make it */
static void tev_map_cached(const uint32_t* bp, unsigned ntexgen, const WiiGxTevExtra* ex, WiiPicaState* st)
{
    /* looked up without making a key first: hash and compare the registers where they are (83 words) */
    uint32_t avg[8], stx[8];
    memcpy(avg, ex->tex_avg, sizeof avg); memcpy(stx, ex->stage_tex, sizeof stx);
    const uint32_t known = ex->avg_known | (uint32_t)(ex->ind_done & 0xFF) << 8;
    const uint32_t gen = bp[0x00] & ~BP_GEN_CULL;
    uint32_t h = gen ^ ntexgen << 27 ^ known << 13;
    h = wii_words_hash(h, bp + 0xC0, 40); h = wii_words_hash(h, bp + 0x28, 8); h = wii_words_hash(h, bp + 0xF6, 8);
    h = wii_words_hash(h, G.kregs, 8); h = wii_words_hash(h, stx, 8); h = wii_words_hash(h, avg, 8);
    TevCacheEnt* e = &g_tevc[(h ^ h >> 17) % TEV_CACHE];
    const TevKey* k = &e->key;
    if (!g_tev_fresh && e->valid && k->genmode == gen && k->ntexgen == ntexgen && k->known == known && wii_words_same(k->env, bp + 0xC0, 40) &&
        wii_words_same(k->order, bp + 0x28, 8) && wii_words_same(k->ksel, bp + 0xF6, 8) && wii_words_same(k->kregs, G.kregs, 8) &&
        wii_words_same(k->stage_tex, stx, 8) && wii_words_same(k->tex_avg, avg, 8)) {
        /* only what wii_gx_tev_map writes; the rest of st is update_state's */
        st->nstages = e->st.nstages; memcpy(st->st, e->st.st, sizeof st->st);
        st->buf_upd_rgb = e->st.buf_upd_rgb; st->buf_upd_a = e->st.buf_upd_a; memcpy(st->buf_color, e->st.buf_color, 4);
        G.map = e->map; g_tev_name = e->name;
        if (e->approximated) for (int i = 0; i < WII_GX_APPROX_COUNT; i++) G.stats.approx[i] += e->approx[i];
        g_tevc_hits++;
        return;
    }
    uint64_t before[WII_GX_APPROX_COUNT];
    memcpy(before, G.stats.approx, sizeof before);
    wii_gx_tev_map(bp, G.kregs, ntexgen, ex, st, &G.map, G.stats.approx);
    e->valid = 1; e->st = *st; e->map = G.map;
    e->name = hash_bytes((const uint8_t*)st->st, (size_t)st->nstages * sizeof st->st[0]) ^
              hash_bytes((const uint8_t*)(const uint32_t[3]){(uint32_t)st->nstages, st->buf_upd_rgb | (uint32_t)st->buf_upd_a << 8, st->buf_color[0] | (uint32_t)st->buf_color[1] << 8 | (uint32_t)st->buf_color[2] << 16 | (uint32_t)st->buf_color[3] << 24}, 12);
    g_tev_name = e->name;
    e->key.genmode = gen; e->key.ntexgen = ntexgen; e->key.known = known;
    memcpy(e->key.env, bp + 0xC0, sizeof k->env); memcpy(e->key.order, bp + 0x28, sizeof k->order); memcpy(e->key.ksel, bp + 0xF6, sizeof k->ksel);
    memcpy(e->key.kregs, G.kregs, sizeof k->kregs); memcpy(e->key.stage_tex, stx, sizeof stx); memcpy(e->key.tex_avg, avg, sizeof avg);
    e->approximated = 0;
    for (int i = 0; i < WII_GX_APPROX_COUNT; i++) { e->approx[i] = G.stats.approx[i] - before[i]; e->approximated |= e->approx[i] != 0; }
    g_tevc_misses++;
}

/* What update_state and the plan were last made from (2026-12-22): the game sends whole materials again and again with the
 * same values, so a register write only counts when it changes something (bp_write, xf_write, run), the TEV map is made
 * again only when its inputs changed, and the vertex plan only when a result it reads changed. */
static struct {
    int ind_done; unsigned avg_known, ntexgen;                          /* tev_map_cached's other inputs */
    uint32_t stage_tex[8], tex_avg[8];
    WiiGxTevMap map;                                                    /* what the plan reads */
    uint32_t unit[WII_PICA_TEXUNITS][8];                                /* per unit: has a texture, iw, ih, w, h, unit_div as bits */
} g_was;

/* ---------------------------------------------------------------- work that changes nothing (wii_gx.h wii_gx_opt_skip)
 * Hardware run 9 (CIA 39, 2026-12-22): 24 ms of GPU time a frame on the world map, 14 - 16 in the levels. In both about 45 % of the pixels
 * changed nothing: the game copies a cleared EFB twice for an effect that is not on, draws those copies over the screen (alpha 0:
 * every pixel fails the alpha test), draws a menu's dark sheet with alpha 0, and clears what is clear. And beside the picture (rows
 * 456 and on) it draws its 20 light maps and some animated tiles in every frame, each copied to a texture that held the same already:
 * the GPU changes its target 40 times a frame for that. */
int wii_gx_opt_skip = 1;
int wii_gx_opt_cullface = 1, wii_gx_opt_chunks = 1, wii_gx_opt_unify = 1, wii_gx_opt_order = 1;
static EfbMap g_now, g_meant;                    /* what the GPU's EFB holds / what it would hold without the runs held back or drawn beside the picture */
static struct { uint32_t rgb, a, z; int left_out; } g_clr = {0, 0, 0, 1};     /* the last picture's clear; the last frame was left out */

/* 1. Runs without effect. What the combiners make of zeros and ones, as bits: a value is 0 / 1 in every pixel */
enum { Z_RGB = 1, Z_A = 2, O_RGB = 4, O_A = 8 };                         /* of a colour */
enum { Z = 1, O = 2 };                                                   /* of an operand */
static unsigned known_of(const uint8_t c[4])
{
    return (unsigned)((c[0] | c[1] | c[2]) == 0) * Z_RGB | (unsigned)(c[3] == 0) * Z_A | (unsigned)((c[0] & c[1] & c[2]) == 255) * O_RGB | (unsigned)(c[3] == 255) * O_A;
}
static unsigned tev_op(unsigned in, unsigned op, int alpha)              /* the operand made from a source */
{
    const int rgb = alpha ? op >= 2 : (op & ~1u) != PICA_OPC_ALPHA;
    const unsigned v = rgb ? (in & Z_RGB ? Z : 0) | (in & O_RGB ? O : 0) : (in & Z_A ? Z : 0) | (in & O_A ? O : 0);
    return op & 1 ? v >> 1 | (v & 1) << 1 : v;
}
static unsigned tev_func(unsigned f, unsigned a, unsigned b, unsigned c)
{
    #define NOT(x) ((x) >> 1 | ((x) & 1) << 1)
    switch (f) {
    case PICA_REPLACE: return a;
    case PICA_MODULATE: return ((a | b) & Z) | (a & b & O);
    case PICA_ADD: return (a & b & Z) | ((a | b) & O);
    case PICA_INTERPOLATE: { const unsigned n = NOT(c); return ((a | c) & (b | n) & Z) | (((a & c) | (b & n)) & O); }
    case PICA_SUBTRACT: return ((a & Z) | (b >> 1 & Z)) | (a & (b << 1) & O);
    case PICA_MULTIPLY_ADD: return ((a | b) & c & Z) | (c & O);
    case PICA_ADD_MULTIPLY: return (c & Z) | (a & b & Z) | ((a | b) & c & O);
    default: return 0;
    }
    #undef NOT
}
static unsigned tev_bits(const WiiPicaState* st, unsigned prim, const unsigned tex[WII_PICA_TEXUNITS])
{
    unsigned prev = Z_RGB | Z_A, buf = Z_RGB | Z_A, next = known_of(st->buf_color);
    for (int i = 0; i < st->nstages; i++) {
        const WiiPicaStage* q = &st->st[i];
        unsigned v[2];
        for (int al = 0; al < 2; al++) {
            unsigned o[3];
            const uint8_t *src = al ? q->src_a : q->src_rgb, *op = al ? q->op_a : q->op_rgb;
            for (int j = 0; j < 3; j++) {
                const unsigned c = src[j] == PICA_SRC_PRIMARY ? prim : src[j] >= PICA_SRC_TEX0 && src[j] < PICA_SRC_TEX0 + WII_PICA_TEXUNITS ? tex[src[j] - PICA_SRC_TEX0] :
                                   src[j] == PICA_SRC_CONSTANT ? known_of(q->konst) : src[j] == PICA_SRC_PREVIOUS_BUFFER ? buf : src[j] == PICA_SRC_PREVIOUS ? prev : 0;
                o[j] = tev_op(c, op[j], al);
            }
            v[al] = tev_func(al ? q->func_a : q->func_rgb, o[0], o[1], o[2]);
        }
        prev = (v[0] & Z ? Z_RGB : 0) | (v[0] & O ? O_RGB : 0) | (v[1] & Z ? Z_A : 0) | (v[1] & O ? O_A : 0);
        buf = next;
        if (i < 4 && (st->buf_upd_rgb >> i) & 1) next = (next & ~(unsigned)(Z_RGB | O_RGB)) | (prev & (Z_RGB | O_RGB));
        if (i < 4 && (st->buf_upd_a >> i) & 1) next = (next & ~(unsigned)(Z_A | O_A)) | (prev & (Z_A | O_A));
    }
    return prev;
}
static int passes_zero(unsigned f, unsigned ref)                         /* the alpha test of a pixel with alpha 0 */
{
    switch (f) {
    case PICA_NEVER: return 0; case PICA_ALWAYS: return 1; case PICA_EQUAL: return ref == 0; case PICA_NOTEQUAL: return ref != 0;
    case PICA_LESS: return ref != 0; case PICA_LEQUAL: return 1; case PICA_GREATER: return 0; default: return ref == 0;
    }
}
/* st is G.st; bits of the last stage's colour; outside: the part of a texture. The same few states come back all the time */
static struct { uint64_t name; uint32_t in; uint8_t set, bits; } g_known[128];
static unsigned tev_known(const WiiPicaState* st, unsigned prim, int outside)
{
    unsigned tex[WII_PICA_TEXUNITS]; uint32_t in = prim;
    for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
        const WiiGxTex* t = u < st->ntex ? st->tex[u].tex : NULL;
        tex[u] = !t ? 0 : t->flat ? known_of(t->avg) : outside && t->part ? Z_A | Z_RGB : 0;     /* (a part: a copy of the alpha alone, r = g = b = a) */
        in = in << 4 | tex[u];
    }
    const unsigned i = ((uint32_t)g_tev_name ^ (uint32_t)(g_tev_name >> 32) ^ in * 0x9E3779B1u >> 20) % 128;
    if (g_known[i].set && g_known[i].name == g_tev_name && g_known[i].in == in) return g_known[i].bits;
    const unsigned b = tev_bits(st, prim, tex);
    g_known[i].name = g_tev_name; g_known[i].in = in; g_known[i].bits = (uint8_t)b; g_known[i].set = 1;
    return b;
}
/* does a draw in this state change any pixel? 0: it may, 1: none. prim: bits of the vertex colour; outside: only where a texture that
 * is transparent but for a part (WiiGxTex part) is read outside it */
static int state_dead(const WiiPicaState* st, unsigned prim, int outside)
{
    if ((!st->zwrite && !st->write_rgb && !st->write_a) || st->cull == WII_PICA_CULL_ALL) return 1;
    const int fails = st->atest_on && !passes_zero(st->atest_func, st->atest_ref);
    const int keeps = st->blend_on && !st->zwrite && st->blend_eq == PICA_BLEND_ADD && (st->blend_dst == PICA_BF_ONE || st->blend_dst == PICA_BF_1M_SRC_ALPHA);
    if (!fails && !keeps) return 0;
    const unsigned k = tev_known(st, prim, outside);
    if (!(k & Z_A)) return 0;
    return fails || st->blend_src == PICA_BF_SRC_ALPHA || st->blend_src == PICA_BF_ZERO || (k & Z_RGB);
}

/* ---- textures past the PICA's 3 units (hardware run 9, 2026-12-22: newly opened paths on the world map were white)
 * A stage whose texture has no unit left reads a constant. For a texture from RAM that is its mean colour; what an EFB copy holds only
 * the GPU knew, and the guess was white: right for a light map that is multiplied in, wrong for the paths' last stage, which goes from
 * the path's colour towards white by the light map's: all white. Now the backend gives such a copy's texels back (WiiGxTex want_px,
 * px), and a texture looked up by the vertex normals (all light maps are) is read where the run's normals point (drop_colours). */
static const uint8_t* tex_px(const WiiGxTex* t) { return t->data ? t->data : t->px; }
static void efb_mean(WiiGxTex* t)
{
    if (!t->want_px) { t->want_px = 1; t->px_late = !t->data; }
    if (!tex_px(t) || t->avg_gen == t->px_gen) return;
    WiiGxTex q = *t;
    q.data = (uint8_t*)(uintptr_t)tex_px(t);
    uint32_t sum[4] = {0, 0, 0, 0}, n = 0;
    const unsigned dx = t->iw > 64 ? t->iw / 64 : 1, dy = t->ih > 64 ? t->ih / 64 : 1;
    for (unsigned y = dy / 2; y < t->ih; y += dy)
        for (unsigned x = dx / 2; x < t->iw; x += dx, n++) {
            uint8_t c[4];
            wii_gx_texel(&q, x, y, c);
            for (int k = 0; k < 4; k++) sum[k] += c[k];
        }
    for (int k = 0; k < 4; k++) t->avg[k] = (uint8_t)((sum[k] + n / 2) / n);
    t->avg_known = 1; t->avg_gen = t->px_gen;
}
static int g_marked;                             /* efb_drawn_here: the last run's marks still hold */
static uint8_t g_base_avg[8][4];                 /* tex_avg as update_state made it (g_was.tex_avg: as last used) */
static void drop_use(const uint32_t avg[8])      /* the TEV map once more with other constants for the left-out textures */
{
    if (wii_words_same(avg, g_was.tex_avg, 8)) return;
    WiiGxTevExtra ex;
    ex.stage_tex = (const uint8_t (*)[2])(const void*)g_was.stage_tex; ex.ind_done = g_was.ind_done; ex.avg_known = g_was.avg_known;
    memcpy(ex.tex_avg, avg, sizeof ex.tex_avg);
    tev_map_cached(G.bp, g_was.ntexgen, &ex, &G.st);
    memcpy(g_was.tex_avg, avg, sizeof g_was.tex_avg);
}

static void update_state(void)
{
    const uint32_t* bp = G.bp;
    WiiPicaState* st = &G.st;
    const unsigned ntexgen = G.xf[0x103F] & 15;
    uint32_t stx[8], avg[8];
    uint8_t (*const stage_tex)[2] = (uint8_t (*)[2])(void*)stx;
    const int ind_done = plan_indirect(ntexgen, stage_tex);
    /* mean colors, only needed when a draw reads more than 3 (texmap, texcoord) pairs */
    WiiGxTevExtra ex;
    ex.stage_tex = (const uint8_t (*)[2])stage_tex; ex.ind_done = ind_done; ex.avg_known = 0;
    memset(ex.tex_avg, 255, sizeof ex.tex_avg);
    {
        const unsigned ns = ((bp[0x00] >> 10) & 15) + 1;
        unsigned ntexstages = 0;                     /* an upper bound of the pairs */
        for (unsigned s = 0; s < ns; s++) {
            const uint32_t order = bp[0x28 + s / 2] >> (12 * (s & 1));
            if (((order >> 6) & 1) && ((order >> 3) & 7) < ntexgen) ntexstages++;
        }
        if (ntexstages > WII_PICA_TEXUNITS)
            for (unsigned s = 0; s < ns; s++) {
                const uint32_t order = bp[0x28 + s / 2] >> (12 * (s & 1));
                if (!((order >> 6) & 1) || stage_tex[s][0] != 0xFF) continue;
                uint32_t m0;
                const WiiGxTex* t = texture(order & 7, &m0);
                for (int i = 0; i < G.n_efb; i++) if (t == &G.efb[i].tex) efb_mean(&G.efb[i].tex);
                memcpy(ex.tex_avg[order & 7], t->avg, 4);
                if (t->avg_known) ex.avg_known |= (uint8_t)(1u << (order & 7));
            }
    }
    memcpy(avg, ex.tex_avg, sizeof avg);
    memcpy(g_base_avg, avg, sizeof avg);
    if (g_tev_dirty || ntexgen != g_was.ntexgen || ex.ind_done != g_was.ind_done || ex.avg_known != g_was.avg_known ||
        !wii_words_same(stx, g_was.stage_tex, 8) || !wii_words_same(avg, g_was.tex_avg, 8)) {
        tev_map_cached(bp, ntexgen, &ex, st);
        g_tev_dirty = 0;
        g_was.ind_done = ex.ind_done; g_was.avg_known = ex.avg_known; g_was.ntexgen = ntexgen;
        memcpy(g_was.stage_tex, stx, sizeof stx); memcpy(g_was.tex_avg, avg, sizeof avg);
    } else G.stats.tev_kept++;
    st->ntex = G.map.ntex;
    G.seams = 0; memset(G.unit_seam, 0, sizeof G.unit_seam);
    static const uint8_t wrap[4] = {PICA_WRAP_CLAMP, PICA_WRAP_REPEAT, PICA_WRAP_MIRROR, PICA_WRAP_CLAMP};
    for (int u = 0; u < G.map.ntex; u++) {
        G.unit_div[u][0] = G.unit_div[u][1] = 1.0f;
        if (G.map.unit_map_texmap[u] >= 8) {         /* a baked indirect stage */
            const unsigned s = G.map.unit_map_texmap[u] - 8u;
            st->tex[u].tex = G.stage_bake[s].tex;
            st->tex[u].wrap_s = wrap[G.stage_bake[s].wrap_s]; st->tex[u].wrap_t = wrap[G.stage_bake[s].wrap_t];
            st->tex[u].linear = G.stage_bake[s].linear; st->tex[u].small = 0;
            G.unit_div[u][0] = G.stage_bake[s].div_s; G.unit_div[u][1] = G.stage_bake[s].div_t;
            continue;
        }
        uint32_t m0 = 0; unsigned bad;
        st->tex[u].tex = texture(G.map.unit_map_texmap[u], &m0);
        st->tex[u].wrap_s = wrap[m0 & 3]; st->tex[u].wrap_t = wrap[(m0 >> 2) & 3];
        st->tex[u].linear = (uint8_t)((m0 >> 4) & 1);
        st->tex[u].small = (uint8_t)small_ok(bp, m0, st->tex[u].tex->seam, &bad);
        G.unit_seam[u] = (uint8_t)bad; G.seams |= bad;
    }
    /* blend: BP 0x41 bit 0 blend, 1 logic op, 3 color update, 4 alpha update, 5-7 dst factor, 8-10 src factor,
     * 11 subtract, 12-15 logic op. EFB formats without alpha (PE control BP 0x43 bits 0-2: 0 RGB8_Z24,
     * 2 RGB565_Z16): destination alpha reads 1 and alpha is not written. */
    const uint32_t bl = bp[0x41];
    const unsigned pfmt = bp[0x43] & 7;
    const int dst_has_alpha = !(pfmt == 0 || pfmt == 2);
    st->write_rgb = (bl >> 3) & 1;
    st->write_a = (uint8_t)(((bl >> 4) & 1) && dst_has_alpha);
    st->blend_on = 0; st->blend_eq = PICA_BLEND_ADD; st->blend_src = PICA_BF_ONE; st->blend_dst = PICA_BF_ZERO;
    if (bl & 1) {
        st->blend_on = 1;
        if ((bl >> 11) & 1) { st->blend_eq = PICA_BLEND_REVERSE_SUBTRACT; st->blend_src = st->blend_dst = PICA_BF_ONE; }
        else {
            static const uint8_t srcf[8] = {PICA_BF_ZERO, PICA_BF_ONE, PICA_BF_DST_COLOR, PICA_BF_1M_DST_COLOR, PICA_BF_SRC_ALPHA, PICA_BF_1M_SRC_ALPHA, PICA_BF_DST_ALPHA, PICA_BF_1M_DST_ALPHA};
            static const uint8_t dstf[8] = {PICA_BF_ZERO, PICA_BF_ONE, PICA_BF_SRC_COLOR, PICA_BF_1M_SRC_COLOR, PICA_BF_SRC_ALPHA, PICA_BF_1M_SRC_ALPHA, PICA_BF_DST_ALPHA, PICA_BF_1M_DST_ALPHA};
            st->blend_src = srcf[(bl >> 8) & 7]; st->blend_dst = dstf[(bl >> 5) & 7];
            if (!dst_has_alpha) {
                if (st->blend_src == PICA_BF_DST_ALPHA) st->blend_src = PICA_BF_ONE; else if (st->blend_src == PICA_BF_1M_DST_ALPHA) st->blend_src = PICA_BF_ZERO;
                if (st->blend_dst == PICA_BF_DST_ALPHA) st->blend_dst = PICA_BF_ONE; else if (st->blend_dst == PICA_BF_1M_DST_ALPHA) st->blend_dst = PICA_BF_ZERO;
            }
        }
    } else if ((bl >> 1) & 1) {
        if (((bl >> 12) & 15) != 3) G.stats.approx[WII_GX_APPROX_BLEND]++;   /* only COPY is a plain write */
    }
    unsigned ref;
    const unsigned f = alpha_test(bp[0xF3], &ref);
    if (f & ALPHA_APPROX) G.stats.approx[WII_GX_APPROX_ALPHA_CMP]++;
    st->atest_on = (f & 7) != 7; st->atest_func = gx_cmp_to_pica(f & 7); st->atest_ref = (uint8_t)ref;
    /* z mode BP 0x40: 0 enable, 1-3 func, 4 update */
    const uint32_t zm = bp[0x40];
    st->ztest_on = zm & 1; st->zfunc = gx_cmp_to_pica((zm >> 1) & 7); st->zwrite = (uint8_t)((zm & 1) && ((zm >> 4) & 1));
    /* cull mode: BP 0x00 bits 14-15: 0 none, 1 back faces, 2 front faces, 3 all; a front face is wound clockwise on the screen.
     * (Lines and points are never culled: they do not come here.) */
    static const uint8_t cull[4] = {WII_PICA_CULL_NONE, WII_PICA_CULL_CCW, WII_PICA_CULL_CW, WII_PICA_CULL_ALL};
    st->cull = wii_gx_opt_cullface ? cull[(bp[0x00] >> 14) & 3] : WII_PICA_CULL_NONE;
    /* scissor (gx_render.py: -342 offset, inclusive) */
    const uint32_t sc0 = bp[0x20], sc1 = bp[0x21];
    st->sc_y0 = (int16_t)((sc0 & 0x7FF) - 342); st->sc_x0 = (int16_t)(((sc0 >> 12) & 0x7FF) - 342);
    st->sc_y1 = (int16_t)((sc1 & 0x7FF) - 342 + 1); st->sc_x1 = (int16_t)(((sc1 >> 12) & 0x7FF) - 342 + 1);
    G.state_dirty = 0;
    G.stats.state_updates++;
    G.dead_may = state_dead(st, Z_RGB | Z_A | O_RGB | O_A, 1);
    /* the plan reads the map, unit_div and the texture sizes */
    _Static_assert(sizeof G.map % 4 == 0, "compared as words");
    int same = wii_words_same(&g_was.map, &G.map, sizeof G.map / 4);
    if (!same) g_was.map = G.map;
    uint32_t unit[WII_PICA_TEXUNITS][8];
    for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
        const WiiGxTex* tx = st->tex[u].tex;
        uint32_t* w = unit[u];
        if (tx) { w[0] = 1; w[1] = tx->iw; w[2] = tx->ih; w[3] = tx->w; w[4] = tx->h; } else w[0] = w[1] = w[2] = w[3] = w[4] = 0;
        memcpy(w + 5, G.unit_div[u], sizeof G.unit_div[u]); w[7] = 0;
    }
    if (!wii_words_same(unit, g_was.unit, sizeof unit / 4)) { memcpy(g_was.unit, unit, sizeof unit); same = 0; }
    if (!same) g_vgen++;
}

/* ---------------------------------------------------------------- vertices */
static const uint8_t COMP_SIZE[8] = {1, 1, 2, 2, 4, 0, 0, 0};
static const uint8_t COLOR_SIZE[8] = {2, 3, 4, 2, 3, 4, 0, 0};

typedef struct { uint8_t kind, attr, desc, size; uint8_t cnt, fmt, shift; } Item;
enum { IT_PNMTX, IT_TEXMTX, IT_POS, IT_NRM, IT_COL, IT_TEX };
typedef struct { uint32_t key[5]; int size, n; Item it[20]; } Reader;
static Reader g_rd[8];

static const Reader* vertex_reader(unsigned fmt)
{
    const uint32_t lo = G.cp[0x50], hi = G.cp[0x60], a = G.cp[0x70 + fmt], b = G.cp[0x80 + fmt], c = G.cp[0x90 + fmt];
    Reader* r = &g_rd[fmt];
    if (r->size >= 0 && r->key[0] == lo && r->key[1] == hi && r->key[2] == a && r->key[3] == b && r->key[4] == c && r->n) return r;
    memset(r, 0, sizeof *r);
    r->key[0] = lo; r->key[1] = hi; r->key[2] = a; r->key[3] = b; r->key[4] = c;
    int size = 0, n = 0;
    if (lo & 1) { r->it[n++] = (Item){IT_PNMTX, 0, 1, 1, 0, 0, 0}; size += 1; }
    for (int i = 0; i < 8; i++) if ((lo >> (1 + i)) & 1) { r->it[n++] = (Item){IT_TEXMTX, (uint8_t)i, 1, 1, 0, 0, 0}; size += 1; }
#define ADD(K, ATTR, DESC, DIRECT, CNT, FMT, SH) do { const unsigned d_ = (DESC); if (d_) { const int s_ = d_ == 1 ? (int)(DIRECT) : (int)d_ - 1; \
        r->it[n++] = (Item){K, (uint8_t)(ATTR), (uint8_t)d_, (uint8_t)s_, (uint8_t)(CNT), (uint8_t)(FMT), (uint8_t)(SH)}; size += s_; } } while (0)
    const unsigned pcnt = bitsu(a, 0, 1), pfmt = bitsu(a, 1, 3), psh = bitsu(a, 4, 5);
    ADD(IT_POS, 0, bitsu(lo, 9, 2), (pcnt ? 3 : 2) * COMP_SIZE[pfmt], pcnt ? 3 : 2, pfmt, psh);
    const unsigned nd = bitsu(lo, 11, 2);
    if (nd) {
        const unsigned nn = bitsu(a, 9, 1) ? 9 : 3, nf = bitsu(a, 10, 3);
        const int s = nd == 1 ? (int)(nn * COMP_SIZE[nf]) : (int)(nd - 1) * ((nn == 9 && bitsu(a, 31, 1)) ? 3 : 1);
        r->it[n++] = (Item){IT_NRM, 1, (uint8_t)nd, (uint8_t)s, 3, (uint8_t)nf, 0}; size += s;
    }
    ADD(IT_COL, 0, bitsu(lo, 13, 2), COLOR_SIZE[bitsu(a, 14, 3)], 0, bitsu(a, 14, 3), 0);
    ADD(IT_COL, 1, bitsu(lo, 15, 2), COLOR_SIZE[bitsu(a, 18, 3)], 0, bitsu(a, 18, 3), 0);
    const unsigned tex[8][3] = {
        {bitsu(a, 21, 1), bitsu(a, 22, 3), bitsu(a, 25, 5)}, {bitsu(b, 0, 1), bitsu(b, 1, 3), bitsu(b, 4, 5)},
        {bitsu(b, 9, 1), bitsu(b, 10, 3), bitsu(b, 13, 5)}, {bitsu(b, 18, 1), bitsu(b, 19, 3), bitsu(b, 22, 5)},
        {bitsu(b, 27, 1), bitsu(b, 28, 3), bitsu(c, 0, 5)}, {bitsu(c, 5, 1), bitsu(c, 6, 3), bitsu(c, 9, 5)},
        {bitsu(c, 14, 1), bitsu(c, 15, 3), bitsu(c, 18, 5)}, {bitsu(c, 23, 1), bitsu(c, 24, 3), bitsu(c, 27, 5)} };
    for (int i = 0; i < 8; i++)
        ADD(IT_TEX, i, bitsu(hi, 2 * i, 2), (tex[i][0] ? 2 : 1) * COMP_SIZE[tex[i][1]], tex[i][0] ? 2 : 1, tex[i][1], tex[i][2]);
#undef ADD
    r->size = size; r->n = n;
    return r;
}

static inline __attribute__((always_inline)) float comp_val(const uint8_t* p, unsigned fmt)
{
    switch (fmt) {
    case 0: return (float)p[0];
    case 1: return (float)(int8_t)p[0];
    case 2: return (float)be16(p);
    case 3: return (float)(int16_t)be16(p);
    case 4: return f32u(be32(p));
    default: return 0.0f;
    }
}

static void color_bytes(unsigned fmt, const uint8_t* b, uint8_t* o)
{
    switch (fmt) {
    case 0: c565(be16(b), o); o[3] = 255; break;
    case 1: case 2: o[0] = b[0]; o[1] = b[1]; o[2] = b[2]; o[3] = 255; break;
    case 3: { const uint32_t v = be16(b); o[0] = (uint8_t)(((v >> 12) & 15) * 17); o[1] = (uint8_t)(((v >> 8) & 15) * 17);
              o[2] = (uint8_t)(((v >> 4) & 15) * 17); o[3] = (uint8_t)((v & 15) * 17); break; }
    case 4: { const uint32_t v = (uint32_t)b[0] << 16 | (uint32_t)b[1] << 8 | b[2];
              for (int k = 0; k < 4; k++) { o[k] = (uint8_t)(((v >> (18 - 6 * k)) & 63) * 255 / 63); }
              break; }
    default: o[0] = b[0]; o[1] = b[1]; o[2] = b[2]; o[3] = b[3]; break;
    }
}

typedef struct {
    uint8_t pn, tm[8];
    float pos[3], nrm[3];
    uint8_t col[2][4]; uint8_t has_col[2];
    float tex[8][2]; uint8_t has_tex[8];
} RawVtx;

static int read_vertex(const Reader* rd, const uint8_t* p, RawVtx* v)
{
    const uint32_t mi_a = G.xf[0x1018], mi_b = G.xf[0x1019];
    v->pn = mi_a & 63;
    v->tm[0] = (mi_a >> 6) & 63; v->tm[1] = (mi_a >> 12) & 63; v->tm[2] = (mi_a >> 18) & 63; v->tm[3] = (mi_a >> 24) & 63;
    v->tm[4] = mi_b & 63; v->tm[5] = (mi_b >> 6) & 63; v->tm[6] = (mi_b >> 12) & 63; v->tm[7] = (mi_b >> 18) & 63;
    v->pos[0] = v->pos[1] = v->pos[2] = 0; v->nrm[0] = v->nrm[1] = 0; v->nrm[2] = 1;
    v->has_col[0] = v->has_col[1] = 0;
    memset(v->has_tex, 0, sizeof v->has_tex);
    for (int k = 0; k < rd->n; k++) {
        const Item* it = &rd->it[k];
        const uint8_t* raw = p; p += it->size;
        if (it->kind == IT_PNMTX) { v->pn = raw[0]; continue; }
        if (it->kind == IT_TEXMTX) { v->tm[it->attr] = raw[0]; continue; }
        if (it->kind == IT_NRM) {
            const unsigned cs = COMP_SIZE[it->fmt] ? COMP_SIZE[it->fmt] : 4;
            if (it->desc != 1) {
                const unsigned idx = it->desc == 2 ? raw[0] : (unsigned)be16(raw);
                wii_gx_ram_kind = WII_GX_RAM_VERTEX;
                raw = ram_ptr(G.cp[0xA1] + idx * G.cp[0xB1], 3 * cs);
                if (!raw) { G.stats.approx[WII_GX_APPROX_RAM]++; continue; }
            }
            const unsigned f = COMP_SIZE[it->fmt] ? it->fmt : 4;
            for (int j = 0; j < 3; j++) {
                float x = comp_val(raw + j * cs, f);
                if (f <= 1) x *= 1.0f / 64.0f; else if (f <= 3) x *= 1.0f / 16384.0f;   /* = the division (power of 2) */
                v->nrm[j] = x;
            }
            continue;
        }
        const unsigned arr = it->kind == IT_POS ? 0 : it->kind == IT_COL ? 2u + it->attr : 4u + it->attr;
        if (it->desc != 1) {
            const unsigned idx = it->desc == 2 ? raw[0] : (unsigned)be16(raw);
            const unsigned nb = it->kind == IT_COL ? COLOR_SIZE[it->fmt] : it->cnt * (COMP_SIZE[it->fmt] ? COMP_SIZE[it->fmt] : 4u);
            wii_gx_ram_kind = WII_GX_RAM_VERTEX;
            raw = ram_ptr(G.cp[0xA0 + arr] + idx * G.cp[0xB0 + arr], nb);
            if (!raw) { static const uint8_t zero[16]; G.stats.approx[WII_GX_APPROX_RAM]++; raw = zero; }
        }
        if (it->kind == IT_COL) { color_bytes(it->fmt, raw, v->col[it->attr]); v->has_col[it->attr] = 1; continue; }
        const unsigned f = COMP_SIZE[it->fmt] ? it->fmt : 4, cs = COMP_SIZE[f];
        float vals[3] = {0, 0, 0};
        const float sc = 1.0f / (float)(1u << it->shift);   /* x * 2^-s == x / 2^s exactly */
        for (unsigned j = 0; j < it->cnt; j++) {
            vals[j] = comp_val(raw + j * cs, f);
            if (f != 4) vals[j] *= sc;
        }
        if (it->kind == IT_POS) { v->pos[0] = vals[0]; v->pos[1] = vals[1]; v->pos[2] = it->cnt == 3 ? vals[2] : 0.0f; }
        else { v->tex[it->attr][0] = vals[0]; v->tex[it->attr][1] = it->cnt == 2 ? vals[1] : 0.0f; v->has_tex[it->attr] = 1; }
    }
    return 1;
}

static inline float xff(unsigned a) { return a < XF_SIZE ? G.xfm[a] : 0.0f; }

static inline void mtx_mul(unsigned base, unsigned row, unsigned nrows, const float in[4], float* out)
{
    const unsigned a = base + row * 4;
    if (a + nrows * 4 > XF_SIZE) {               /* past XF memory: rows read 0 (as xff) */
        for (unsigned r = 0; r < nrows; r++)
            out[r] = xff(a + r * 4) * in[0] + xff(a + r * 4 + 1) * in[1] + xff(a + r * 4 + 2) * in[2] + xff(a + r * 4 + 3) * in[3];
        return;
    }
    const float* m = &G.xfm[a];
    for (unsigned r = 0; r < nrows; r++, m += 4) out[r] = m[0] * in[0] + m[1] * in[1] + m[2] * in[2] + m[3] * in[3];
}

/* gx_render.GP.lights: sum over enabled lights of color * diffuse * attenuation (from memory, see there). */
static void lights(unsigned mask, uint32_t reg, const float pv[3], const float n[3], float out[4])
{
    const unsigned dfn = (reg >> 7) & 3, attn_on = (reg >> 9) & 1, spot = (reg >> 10) & 1;
    out[0] = out[1] = out[2] = out[3] = 0;
    for (int i = 0; i < 8; i++) {
        if (!((mask >> i) & 1)) continue;
        const unsigned b = 0x600 + 16 * i;
        float col[4];
        for (int k = 0; k < 4; k++) col[k] = (float)((G.xf[b + 3] >> (24 - 8 * k)) & 0xFF) / 255.0f;
        const float A[3] = {xff(b + 4), xff(b + 5), xff(b + 6)}, K[3] = {xff(b + 7), xff(b + 8), xff(b + 9)};
        const float lp[3] = {xff(b + 10), xff(b + 11), xff(b + 12)}, ld[3] = {xff(b + 13), xff(b + 14), xff(b + 15)};
        float ldir[3], attn;
        if (attn_on && !spot) {
            const float len = sqrtf(lp[0] * lp[0] + lp[1] * lp[1] + lp[2] * lp[2]);
            const float il = 1.0f / (len > 1e-9f ? len : 1e-9f);
            for (int k = 0; k < 3; k++) ldir[k] = lp[k] * il;
            const float nl = n[0] * ldir[0] + n[1] * ldir[1] + n[2] * ldir[2];
            float d = n[0] * ld[0] + n[1] * ld[1] + n[2] * ld[2];
            d = nl >= 0 ? (d > 0 ? d : 0) : 0;
            const float num = A[0] + A[1] * d + A[2] * d * d, den = K[0] + K[1] * d + K[2] * d * d;
            attn = (num > 0 ? num : 0) / (den > 1e-9f ? den : 1e-9f);
        } else {
            float lv[3] = {lp[0] - pv[0], lp[1] - pv[1], lp[2] - pv[2]};
            float dist = sqrtf(lv[0] * lv[0] + lv[1] * lv[1] + lv[2] * lv[2]);
            if (dist < 1e-9f) dist = 1e-9f;
            for (int k = 0; k < 3; k++) ldir[k] = lv[k] / dist;
            if (attn_on) {
                float c = ldir[0] * ld[0] + ldir[1] * ld[1] + ldir[2] * ld[2]; if (c < 0) c = 0;
                const float num = A[0] + A[1] * c + A[2] * c * c, den = K[0] + K[1] * dist + K[2] * dist * dist;
                attn = (num > 0 ? num : 0) / (den > 1e-9f ? den : 1e-9f);
            } else attn = 1.0f;
        }
        const float dot = n[0] * ldir[0] + n[1] * ldir[1] + n[2] * ldir[2];
        const float diff = dfn == 0 ? 1.0f : dfn == 1 ? dot : (dot > 0 ? dot : 0);
        for (int k = 0; k < 4; k++) out[k] += col[k] * diff * attn;
    }
}

static void regc(uint32_t r, uint8_t o[4]) { o[0] = (uint8_t)(r >> 24); o[1] = (uint8_t)(r >> 16); o[2] = (uint8_t)(r >> 8); o[3] = (uint8_t)r; }

/* One vertex: gx_render.GP.transform, then the neutral clip space of wii_gx.h and the PICA unit coordinates. */
/* projection + viewport: constant within a draw (XF writes come between draws), set by draw() */
typedef struct {
    float p0, p1, p2, p3, p4, p5, sx, sy, sz, oz, ax, ay, kx, ky;
    int ortho;
    float txs[WII_PICA_TEXUNITS][2];             /* iw / w, ih / h of the unit's texture */
    uint8_t has_tx[WII_PICA_TEXUNITS];
} DrawConst;
static DrawConst G_dc;
static void draw_const(void)
{
    DrawConst* d = &G_dc;
    if (g_dc_view != g_view_gen) {
    g_dc_view = g_view_gen;
    d->p0 = xff(0x1020); d->p1 = xff(0x1021); d->p2 = xff(0x1022); d->p3 = xff(0x1023); d->p4 = xff(0x1024); d->p5 = xff(0x1025);
    d->ortho = G.xf[0x1026] & 1;
    d->sx = xff(0x101A); d->sy = xff(0x101B); d->sz = xff(0x101C); d->oz = xff(0x101F);
    const float ox = xff(0x101D), oy = xff(0x101E);
    d->kx = 2.0f / (float)G.rect_w; d->ky = 2.0f / (float)G.rect_h;
    d->ax = ox - 342.0f - (float)G.rect_x; d->ay = oy - 342.0f - (float)G.rect_y;
    }
    for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
        const WiiGxTex* tx = G.st.tex[u].tex;
        d->has_tx[u] = tx != NULL;
        if (tx) { d->txs[u][0] = (float)tx->iw / (float)tx->w; d->txs[u][1] = (float)tx->ih / (float)tx->h; }
    }
}

/* GX texture coordinate i of a vertex, before the texture's size comes in */
static void texgen(const RawVtx* v, const uint8_t col[4], unsigned i, float* ps, float* pt)
{
    const unsigned dual = G.xf[0x1012] & 1;
    const uint32_t info = G.xf[0x1040 + i];
    const unsigned stq = (info >> 1) & 1, inform = (info >> 2) & 1, typ = (info >> 4) & 7, row = (info >> 7) & 31;
    float s = 0, t = 0;
    if (typ != 0) {
        if (typ == 2 || typ == 3) { s = col[0] / 255.0f; t = col[1] / 255.0f; }
        else G.stats.approx[WII_GX_APPROX_TEXGEN]++;
    } else {
        float src[4];
        if (row == 0) { src[0] = v->pos[0]; src[1] = v->pos[1]; src[2] = v->pos[2]; src[3] = 1; }
        else if (row == 1) { src[0] = v->nrm[0]; src[1] = v->nrm[1]; src[2] = v->nrm[2]; src[3] = 1; }
        else if (row >= 5 && row <= 12) {
            const unsigned k = row - 5;
            src[0] = v->has_tex[k] ? v->tex[k][0] : 0; src[1] = v->has_tex[k] ? v->tex[k][1] : 0; src[2] = 1; src[3] = 1;
        } else { G.stats.approx[WII_GX_APPROX_TEXGEN]++; src[0] = src[1] = 0; src[2] = src[3] = 1; }
        if (!inform) src[2] = 1.0f;
        float r[3];
        mtx_mul(0, v->tm[i], stq ? 3 : 2, src, r);
        if (!stq) r[2] = 1.0f;
        if (dual) {
            const uint32_t pinfo = G.xf[0x1050 + i];
            if ((pinfo >> 8) & 1) {
                float l = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]); if (l < 1e-9f) l = 1e-9f;
                r[0] /= l; r[1] /= l; r[2] /= l;
            }
            const float r4[4] = {r[0], r[1], r[2], 1.0f};
            mtx_mul(0x500, pinfo & 63, 3, r4, r);
        }
        const float q = fabsf(r[2]) > 1e-9f ? r[2] : 1e-9f;
        s = r[0] / q; t = r[1] / q;
    }
    *ps = s; *pt = t;
}

static void transform(const RawVtx* v, WiiPicaVtx* o)
{
    const DrawConst* d = &G_dc;
    const float in[4] = {v->pos[0], v->pos[1], v->pos[2], 1.0f};
    float pv[3];
    mtx_mul(0, v->pn, 3, in, pv);
    float cx, cy, cz, cw;
    if (d->ortho) { cx = d->p0 * pv[0] + d->p1; cy = d->p2 * pv[1] + d->p3; cz = d->p4 * pv[2] + d->p5; cw = 1.0f; }
    else { cx = d->p0 * pv[0] + d->p1 * pv[2]; cy = d->p2 * pv[1] + d->p3 * pv[2]; cz = d->p4 * pv[2] + d->p5; cw = -pv[2]; }
    o->pos[0] = d->kx * (cx * d->sx + cw * d->ax) - cw;
    o->pos[1] = cw - d->ky * (cy * d->sy + cw * d->ay);
    o->pos[2] = -(cz * d->sz + cw * d->oz) / 16777215.0f;
    o->pos[3] = cw;
    /* color channels */
    const unsigned ncol = G.xf[0x1009] & 3;
    const int ch = G.map.ras_chan;
    uint8_t rgba[2][4];
    float nview[3]; int have_nview = 0;
    for (int part = 0; part < 2; part++) {
        const uint32_t reg = G.xf[0x100E + 2 * part + ch];
        if ((unsigned)ch >= ncol) { memset(rgba[part], 0, 4); continue; }
        uint8_t mat[4];
        if ((reg & 1) && v->has_col[ch]) memcpy(mat, v->col[ch], 4); else regc(G.xf[0x100C + ch], mat);
        if (reg & 2) {
            uint8_t amb[4];
            if (((reg >> 6) & 1) && v->has_col[ch]) memcpy(amb, v->col[ch], 4); else regc(G.xf[0x100A + ch], amb);
            float acc[4] = {amb[0] / 255.0f, amb[1] / 255.0f, amb[2] / 255.0f, amb[3] / 255.0f};
            const unsigned mask = ((reg >> 2) & 15) | (((reg >> 11) & 15) << 4);
            if (mask) {
                if (!have_nview) {
                    const unsigned base = 0x400 + (v->pn & 31) * 3;
                    for (int r = 0; r < 3; r++)
                        nview[r] = xff(base + r * 3) * v->nrm[0] + xff(base + r * 3 + 1) * v->nrm[1] + xff(base + r * 3 + 2) * v->nrm[2];
                    float l = sqrtf(nview[0] * nview[0] + nview[1] * nview[1] + nview[2] * nview[2]);
                    if (l < 1e-9f) l = 1e-9f;
                    for (int r = 0; r < 3; r++) nview[r] /= l;
                    have_nview = 1;
                }
                float lsum[4];
                lights(mask, reg, pv, nview, lsum);
                for (int k = 0; k < 4; k++) acc[k] += lsum[k];
            }
            for (int k = 0; k < 4; k++) {
                const float a = acc[k] < 0 ? 0 : acc[k] > 1 ? 1 : acc[k];
                mat[k] = (uint8_t)(int)(mat[k] * a + 0.5f);
            }
        }
        memcpy(rgba[part], mat, 4);
    }
    o->col[0] = rgba[0][0]; o->col[1] = rgba[0][1]; o->col[2] = rgba[0][2]; o->col[3] = rgba[1][3];
    /* texgen, only for the coordinates the PICA units read */
    for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
        o->tc[u][0] = o->tc[u][1] = 0.0f;
        if (u >= G.map.ntex) continue;
        const unsigned i = G.map.unit_map_texcoord[u];
        float s, t;
        texgen(v, o->col, i, &s, &t);
        s *= G.unit_div[u][0]; t *= G.unit_div[u][1];
        if (G_dc.has_tx[u]) { s *= G_dc.txs[u][0]; t *= G_dc.txs[u][1]; }
        o->tc[u][0] = s; o->tc[u][1] = t;
    }
}

/* ---------------------------------------------------------------- fast vertex path
 * read_vertex + transform above are the reference: one vertex at a time, every register decoded again per vertex
 * (host: ~1300 instructions a vertex; the 3DS world map spent 82% of its GX time there, run 18). The fast path
 * computes the same floats with the same operations in the same order, so it is bit-identical
 * (wii_gx_opt_vtx_check runs both on every draw and compares), in passes over chunks of FAST_CHUNK vertices: one
 * pass per attribute (index fetch, conversion), then the position, the color and one pass per texgen unit, with
 * what is constant within a draw decoded once into a plan. The plan is rebuilt when anything it was made from may
 * have changed (g_vgen: CP registers, XF registers >= 0x1000, update_state, EFB copies, init); matrices are read
 * live from G.xfm. Draws it does not cover take the reference: channels with lights (ambient-only lighting is
 * covered), texgen from colors, binormals or other rows, color formats 6-7, an indexed array not wholly in RAM. Both paths must be compiled alike without
 * fused multiply-add (the 3DS VFPv2 has none; host builds without -march=native or with -ffp-contract=off). */
#define FAST_CHUNK 128
#define FAST_SPAN_MAX (16u << 20)                /* the largest array range asked from G.ram at once */
enum { FSRC_POS, FSRC_NRM, FSRC_TEX };
typedef struct {
    uint8_t kind, attr, mode, f, cnt, span_ok;   /* kind IT_*; mode 0 direct, 1 8-bit index, 2 16-bit index; f: the
                                                    component format 0-4 (the reference's float fallback applied) or
                                                    the color format 0-5; span_ok (indexed): base holds every index
                                                    the mode allows */
    uint16_t off;                                /* byte offset in the vertex */
    float sc;                                    /* scale after conversion when f != 4 */
    const uint8_t* base;
    uint32_t addr, stride, nb;                   /* indexed: array start, stride, bytes per element */
} FastItem;
typedef struct {
    uint8_t src, stq, inform, dual, norm, pvtm, texk, tc, has_tx;
    const float* m;                              /* the first matrix when its index is not per vertex */
    const float* m2;                             /* the dual (post) matrix */
    float ud0, ud1, tx0, tx1;
} FastUnit;
typedef struct {
    uint32_t gen;                                /* g_vgen it was built at (0: none) */
    const Reader* rd;
    int fast, nitems, need_span;                 /* need_span: an indexed item without span_ok (checked per draw) */
    FastItem it[20];
    uint8_t has_pos, has_nrm, need_nrm, pvpn, ortho, col_zero, rgb_vtx, a_vtx, ch;
    uint8_t has_tex[8], zero_tex[8];             /* zero_tex: a unit reads texcoord k the vertex does not have */
    uint8_t mat[4];                              /* material color of the channel (both parts read it) */
    uint8_t lit[2], amb_vtx[2];                  /* part p (0 color, 1 alpha) lit without lights (ambient only);
                                                    its ambient from the vertex color */
    float amb_a[2][4];                           /* else the ambient register / 255, clamped, as transform has it */
    const float* mpos;
    int ntex;
    FastUnit u[WII_PICA_TEXUNITS];
    uint8_t xfp[9];                              /* g_xfp flags of this plan (per vertex) */
    DrawConst dc;
    /* GPU transform (xf_plan): which item fills each gx_xf.v.pica input, how (XC_*), and the uniforms */
    int xf_ok;
    int8_t xf_item[WII_GX_XF_INPUTS];            /* FastItem of the input's array (-1: none, the input is fixed) */
    uint8_t xf_conv[WII_GX_XF_INPUTS];
    int8_t xf_share[WII_GX_XF_INPUTS];           /* the input reads the array of this earlier input (-1: its own) */
    int8_t xf_idx_item[4];                       /* matrix rows per vertex: PNMTX / TEXMTX item per component, -1 fixed */
    uint8_t xf_post[WII_PICA_TEXUNITS];          /* post matrix (dual texgen) of each unit */
    int8_t xf_nrm;                               /* what the u_norm units normalise: >= 0 the normal array of this input, -1 nothing or
                                                    a fixed normal of length 1, -2 something that is no normal */
    uint32_t sig;                                /* vertex cache: hash of all that decides the converted data */
    WiiGxXf xf;                                  /* in[].off, up, rows_dirty are set per run (xf_run, vc_draw) */
} FastPlan;
/* The world map builds ~190 plans a frame, all of them seen before (2026-12-23): kept by everything they are made of (plan_get) */
#define PLAN_SETS 64                            /* of 4 */
#define PLAN_KEY 76
typedef struct { uint32_t n, key[PLAN_KEY]; FastPlan p; } PlanEnt;
static PlanEnt g_plans[PLAN_SETS][4];
static struct { uint32_t tag[4], used[4]; } g_plan_set[PLAN_SETS];               /* tag: the key's hash; used: g_plan_clock */
static uint32_t g_plan_clock;
static FastPlan g_plan_none;
static FastPlan* g_plan_now = &g_plan_none;
#define g_plan (*g_plan_now)
static struct {                                  /* one chunk of attributes as read */
    float pos[FAST_CHUNK][3], nrm[FAST_CHUNK][3], tex[8][FAST_CHUNK][2];
    uint8_t col[2][FAST_CHUNK][4], pn[FAST_CHUNK], tm[8][FAST_CHUNK];
    const uint8_t* src[FAST_CHUNK];
    const uint8_t* vp[FAST_CHUNK];               /* each vertex's data in the stream */
} FS;
typedef struct { const uint8_t* p; unsigned count; unsigned prim; } DrawSeg;   /* one GX draw of a run */
int wii_gx_opt_fast_vtx = 1, wii_gx_opt_vtx_check = 0, wii_gx_opt_runs = 1;

/* host pointer of [addr, addr + maxidx * stride + nb), or NULL; no 32-bit wrap (the reference's addr + idx * stride
 * does not wrap either for such a range) */
static const uint8_t* fast_span(uint32_t addr, uint32_t stride, uint32_t nb, uint32_t maxidx)
{
    const uint64_t span = (uint64_t)maxidx * stride + nb;
    if (!G.ram || span > FAST_SPAN_MAX || (uint64_t)addr + span > 0x100000000ull) return NULL;
    wii_gx_ram_kind = WII_GX_RAM_VERTEX;
    return G.ram(addr, (uint32_t)span);
}

/* ---------------------------------------------------------------- GPU transform: plan
 * The plan of a fast-path draw, turned into the inputs and uniforms of gx_xf.v.pica (wii_gx.h WiiGxXf). The shader
 * repeats transform()'s operations on what read_vertex reads; values that read_vertex scales after conversion are
 * scaled in the shader (exact: powers of two). u16 components are stored XOR 0x8000 (PICA SHORT is signed) with
 * 32768 * scale added back (texcoords), or converted to float (positions, normals: rare). */
enum { XC_NONE, XC_F32, XC_S16, XC_U16X, XC_U16F, XC_B8, XC_COL, XC_IDX };
int wii_gx_opt_xf = 1;
void (*wii_gx_debug_xf)(const WiiGxXf* x, const uint8_t* data, unsigned nverts, const uint16_t* idx, unsigned nidx,
                        const WiiPicaVtx* cpu);

static void xf_set4(float* d, float a, float b, float c, float e) { d[0] = a; d[1] = b; d[2] = c; d[3] = e; }

/* input i gets the array of item k (component format f, cnt components); returns the scale read_vertex applies */
static float xf_array(FastPlan* P, int i, int k, int u16_float)
{
    const FastItem* fi = &P->it[k];
    WiiGxXfInput* in = &P->xf.in[i];
    P->xf_item[i] = (int8_t)k;
    in->cnt = fi->cnt;
    switch (fi->f) {
    case 4: P->xf_conv[i] = XC_F32; in->fmt = WII_GX_XF_FLOAT; in->stride = (uint8_t)(4 * fi->cnt); break;
    case 3: P->xf_conv[i] = XC_S16; in->fmt = WII_GX_XF_SHORT; in->stride = fi->cnt <= 2 ? 4 : 8; break;
    case 2:
        if (u16_float) { P->xf_conv[i] = XC_U16F; in->fmt = WII_GX_XF_FLOAT; in->stride = (uint8_t)(4 * fi->cnt); }
        else { P->xf_conv[i] = XC_U16X; in->fmt = WII_GX_XF_SHORT; in->stride = fi->cnt <= 2 ? 4 : 8; }
        break;
    case 1: P->xf_conv[i] = XC_B8; in->fmt = WII_GX_XF_BYTE; in->stride = 4; break;
    default: P->xf_conv[i] = XC_B8; in->fmt = WII_GX_XF_UBYTE; in->stride = 4; break;
    }
    in->size = in->stride;
    return fi->f == 4 ? 1.0f : fi->sc;
}

static int find_item(const FastPlan* P, unsigned kind, unsigned attr)
{
    for (int k = 0; k < P->nitems; k++) if (P->it[k].kind == kind && (kind == IT_POS || kind == IT_NRM || P->it[k].attr == attr)) return k;
    return -1;
}

static inline uint32_t vc_mix(uint32_t h, uint32_t w) { h = (h ^ w) * 0x9E3779B1u; return h ^ h >> 15; }
static uint32_t vc_gen(const VcEnt* e)
{
    uint32_t g = 0;
    for (unsigned i = 0; i < e->nr; i++)
        for (unsigned k = e->r[i].a; k <= e->r[i].b; k++) g += __atomic_load_n(&g_page_gen[k], __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return g;
}
static int vc_range(VcEnt* e, uint32_t addr, uint32_t len)
{
    const uint32_t a = vc_offset(addr) >> WII_GX_PAGE_SHIFT, b = (vc_offset(addr) + (len ? len - 1 : 0)) >> WII_GX_PAGE_SHIFT;
    if (b >= WII_GX_PAGES || a > b || e->nr >= VC_RANGES) return 0;
    e->r[e->nr].a = (uint16_t)a; e->r[e->nr].b = (uint16_t)b; e->nr++;
    return 1;
}
static void vc_clear(void)
{
    if (g_vc.ent) memset(g_vc.ent, 0, VC_ENTS * sizeof *g_vc.ent);
    g_vc.used = 0; g_vc.want_reset = 0; g_vc.fill = NULL;
}
static VcEnt* vc_find(uint32_t ga, uint32_t sig, uint32_t frame)
{
    const uint32_t h = vc_mix(vc_mix(0x811C9DC5u, ga), sig);
    VcEnt* old = NULL;
    for (unsigned i = 0; i < VC_PROBE; i++) {
        VcEnt* e = &g_vc.ent[(h + i) & (VC_ENTS - 1)];
        if (e->state == VC_FREE) { if (!old) old = e; break; }
        if (e->ga == ga && e->sig == sig) return e;
        if (frame - e->used > VC_RESET_MIN && (!old || frame - e->used > frame - old->used)) old = e;
    }
    if (!old) { g_vc.want_reset = 1; return NULL; }
    /* a reused slot keeps its memory if the GPU no longer reads it (not used in this frame) */
    uint8_t* const data = old->data; const uint32_t cap = old->cap;
    memset(old, 0, sizeof *old);
    old->ga = ga; old->sig = sig; old->data = data; old->cap = cap; old->used = frame; old->state = VC_SEEN;
    return old;
}
/* everything that decides what xf_run writes for a given list: the vertex format, each input's source and conversion,
 * the values of the inputs without an array (the layouts of wii_xf_layout.h repeat them) */
static void vc_sign(FastPlan* P)
{
    uint32_t h = 0x811C9DC5u;
    for (int i = 0; i < 5; i++) h = vc_mix(h, P->rd->key[i]);
    for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
        const WiiGxXfInput* in = &P->xf.in[i];
        h = vc_mix(h, (uint32_t)in->fmt | (uint32_t)in->cnt << 4 | (uint32_t)in->size << 8 | (uint32_t)P->xf_conv[i] << 16 | (uint32_t)(P->xf_share[i] + 1) << 24);
        if (!in->cnt || i == WII_GX_XF_IDX) for (int c = 0; c < 4; c++) { uint32_t w; memcpy(&w, &in->fixed[c], 4); h = vc_mix(h, w); }
        if (in->cnt && P->xf_share[i] < 0 && P->xf_item[i] >= 0) {
            const FastItem* it = &P->it[P->xf_item[i]];
            h = vc_mix(h, (uint32_t)it->mode | (uint32_t)it->f << 4 | (uint32_t)it->cnt << 8 | (uint32_t)it->off << 16);
            if (it->mode) { h = vc_mix(h, it->addr); h = vc_mix(h, it->stride); }
        }
    }
    for (int c = 0; c < 4; c++) h = vc_mix(h, P->xf_idx_item[c] < 0 ? ~0u : P->it[P->xf_idx_item[c]].off);
    /* what nrm_unit and nrm_same of the entry were found out for */
    uint32_t nu = 0;
    for (int u = 0; u < WII_PICA_TEXUNITS; u++) nu |= (uint32_t)(P->xf.u_on[u] && P->xf.u_norm[u]) << u;
    h = vc_mix(h, nu | (uint32_t)(P->xf_nrm + 2) << 8);
    P->sig = h;
}

static void xf_plan(FastPlan* P, uint32_t mi_a, uint32_t mi_b)
{
    WiiGxXf* x = &P->xf;
    memset(P->xf_item, -1, sizeof P->xf_item); memset(P->xf_share, -1, sizeof P->xf_share); memset(P->xf_idx_item, -1, sizeof P->xf_idx_item);
    P->xf_nrm = -1;
    x->xfm = G.xfm;
    /* position */
    const int kp = P->has_pos ? find_item(P, IT_POS, 0) : -1;
    float psc = 1.0f;
    if (kp >= 0) psc = xf_array(P, WII_GX_XF_POS, kp, 1); else xf_set4(x->in[WII_GX_XF_POS].fixed, 0, 0, 0, 1);
    xf_set4(x->pscale, psc, psc, psc, 1.0f);
    /* view space -> neutral clip space: transform()'s projection + viewport as one matrix (double, then float) */
    {
        const DrawConst* d = &P->dc;
        const double D = 16777215.0, kx = d->kx, ky = d->ky, sx = d->sx, sy = d->sy, sz = d->sz, oz = d->oz, ax = d->ax, ay = d->ay;
        static float vc[4][4];                                       /* the camera rarely changes between two plans */
        if (g_clip_view == g_view_gen) memcpy(x->view_clip, vc, sizeof vc);
        else {
        double A[4][4] = {{0}};
        if (d->ortho) {
            A[0][0] = kx * sx * d->p0; A[0][3] = kx * sx * d->p1 + kx * ax - 1.0;
            A[1][1] = -ky * sy * d->p2; A[1][3] = 1.0 - ky * sy * d->p3 - ky * ay;
            A[2][2] = -sz * d->p4 / D; A[2][3] = -(sz * d->p5 + oz) / D;
            A[3][3] = 1.0;
        } else {
            A[0][0] = kx * sx * d->p0; A[0][2] = kx * sx * d->p1 - kx * ax + 1.0;
            A[1][1] = -ky * sy * d->p2; A[1][2] = -1.0 - ky * sy * d->p3 + ky * ay;
            A[2][2] = (oz - sz * d->p4) / D; A[2][3] = -sz * d->p5 / D;
            A[3][2] = -1.0;
        }
        for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) x->view_clip[r][c] = (float)A[r][c];
        memcpy(vc, x->view_clip, sizeof vc); g_clip_view = g_view_gen;
        }
    }
    /* color: transform()'s channel without lights (fast_col_pass) */
    if (P->col_zero) { xf_set4(x->cacst, 1, 1, 1, 1); }
    else {
        const float sr = P->rgb_vtx ? 1.0f : 0.0f, sa = P->a_vtx ? 1.0f : 0.0f;
        xf_set4(x->csel, sr, sr, sr, sa);
        for (int c = 0; c < 4; c++) x->cmat[c] = (float)P->mat[c] * (1.0f - x->csel[c]);
        for (int c = 0; c < 4; c++) {
            const int part = c == 3;
            if (!P->lit[part]) { x->casel[c] = 0.0f; x->cacst[c] = 1.0f; }
            else if (P->amb_vtx[part]) { x->casel[c] = 1.0f / 255.0f; x->cacst[c] = 0.0f; }
            else { x->casel[c] = 0.0f; x->cacst[c] = P->amb_a[part][c]; }
        }
        const int need = P->rgb_vtx || P->a_vtx || (P->lit[0] && P->amb_vtx[0]) || (P->lit[1] && P->amb_vtx[1]);
        const int kc = need ? find_item(P, IT_COL, P->ch) : -1;
        if (kc >= 0) {
            WiiGxXfInput* in = &x->in[WII_GX_XF_COL];
            P->xf_item[WII_GX_XF_COL] = (int8_t)kc; P->xf_conv[WII_GX_XF_COL] = XC_COL;
            in->fmt = WII_GX_XF_UBYTE; in->cnt = 4; in->stride = in->size = 4;
        } else if (need) { P->xf_ok = 0; return; }   /* cannot happen (rgb_vtx etc. need the item) */
    }
    /* texgen units */
    for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
        const int i = WII_GX_XF_SRC0 + u;
        WiiGxXfInput* in = &x->in[i];
        if (u >= P->ntex) { xf_set4(in->fixed, 0, 0, 0, 1); continue; }
        const FastUnit* U = &P->u[u];
        x->u_on[u] = 1; x->u_stq[u] = U->stq; x->u_dual[u] = U->dual; x->u_norm[u] = U->dual && U->norm;
        P->xf_post[u] = (uint8_t)((U->m2 - &G.xfm[0x500]) / 4);
        const float k0 = U->has_tx ? U->ud0 * U->tx0 : U->ud0, k1 = U->has_tx ? U->ud1 * U->tx1 : U->ud1;
        xf_set4(x->uk[u], k0, k1, 0, 0);
        /* the earlier input reading the same array, if any */
        int share = -1;
        for (int j = WII_GX_XF_SRC0; j < i; j++) {
            const FastUnit* V = &P->u[j - WII_GX_XF_SRC0];
            if (V->src == U->src && (U->src != FSRC_TEX || V->texk == U->texk) && P->xf_item[j] >= 0) { share = j; break; }
        }
        if (U->src == FSRC_POS && kp >= 0) share = WII_GX_XF_POS;
        if (U->src == FSRC_POS) {
            if (kp >= 0) { xf_set4(x->us[u], psc, psc, psc, 0); xf_set4(x->uo[u], 0, 0, 0, 1); }
            else { xf_set4(in->fixed, 0, 0, 0, 1); xf_set4(x->us[u], 1, 1, 1, 0); xf_set4(x->uo[u], 0, 0, 0, 1); }
        } else if (U->src == FSRC_NRM) {
            const int kn = P->has_nrm ? find_item(P, IT_NRM, 0) : -1;
            if (kn >= 0) {
                const float nsc = share >= 0 ? x->us[share - WII_GX_XF_SRC0][0] : xf_array(P, i, kn, 1);
                xf_set4(x->us[u], nsc, nsc, nsc, 0); xf_set4(x->uo[u], 0, 0, 0, 1);
            } else { xf_set4(in->fixed, 0, 0, 1, 1); xf_set4(x->us[u], 1, 1, 1, 0); xf_set4(x->uo[u], 0, 0, 0, 1); share = -1; }
        } else {
            const int kt = P->has_tex[U->texk] ? find_item(P, IT_TEX, U->texk) : -1;
            if (kt >= 0) {
                float tsc; int x16;
                if (share >= 0) { tsc = x->us[share - WII_GX_XF_SRC0][0]; x16 = P->xf_conv[share] == XC_U16X; }
                else { tsc = xf_array(P, i, kt, 0); x16 = P->xf_conv[i] == XC_U16X; }
                const float xo = x16 ? 32768.0f * tsc : 0.0f;
                xf_set4(x->us[u], tsc, tsc, 0, 0); xf_set4(x->uo[u], xo, P->it[kt].cnt == 2 ? xo : 0.0f, 1, 1);
            } else { xf_set4(in->fixed, 0, 0, 0, 1); xf_set4(x->us[u], 1, 1, 0, 0); xf_set4(x->uo[u], 0, 0, 1, 1); share = -1; }
        }
        if (share >= 0) {                        /* the same array: same format, no data of its own */
            const WiiGxXfInput* o = &x->in[share];
            in->fmt = o->fmt; in->cnt = o->cnt; in->stride = in->size = o->size;
            P->xf_item[i] = P->xf_item[share]; P->xf_conv[i] = P->xf_conv[share]; P->xf_share[i] = (int8_t)share; in->twin = (uint8_t)(1 + share);
        }
        if (!U->inform) { x->us[u][2] = 0.0f; x->uo[u][2] = 1.0f; }
        if (x->u_norm[u]) {
            if (U->src != FSRC_NRM || !U->inform) P->xf_nrm = -2;
            else if (in->cnt && P->xf_nrm != -2) P->xf_nrm = (int8_t)(share >= 0 ? share : i);
        }
    }
    /* matrix rows: per vertex (PNMTX / TEXMTX attributes) or the MATINDEX registers */
    uint8_t rows[4] = {(uint8_t)(mi_a & 63), 0, 0, 0};
    int pv = 0;
    if (P->pvpn) { P->xf_idx_item[0] = (int8_t)find_item(P, IT_PNMTX, 0); pv = 1; }
    for (int u = 0; u < P->ntex && u < WII_PICA_TEXUNITS; u++) {
        const unsigned tc = P->u[u].tc;
        rows[1 + u] = (uint8_t)(tc < 4 ? (mi_a >> (6 + 6 * tc)) & 63 : (mi_b >> (6 * (tc - 4))) & 63);
        if (P->u[u].pvtm) { P->xf_idx_item[1 + u] = (int8_t)find_item(P, IT_TEXMTX, tc); pv = 1; }
    }
    WiiGxXfInput* ix = &x->in[WII_GX_XF_IDX];
    if (pv) { ix->fmt = WII_GX_XF_UBYTE; ix->cnt = 4; ix->stride = ix->size = 4; P->xf_conv[WII_GX_XF_IDX] = XC_IDX; }
    for (int c = 0; c < 4; c++) ix->fixed[c] = rows[c];   /* also the constant components of the per-vertex array */
    x->idx_vtx = 0;
    if (pv) for (int c = 0; c < 4; c++) x->idx_vtx |= (uint8_t)((P->xf_idx_item[c] >= 0) << c);
    /* components an array does not have get scale 0 (hardware run 6, gx_xf.v.pica): the result must not depend on
       what the PICA loader fills in (Azahar and the host model: 0, 0, 0, 1; the hardware: not documented here) */
    for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
        const unsigned n = x->in[i].cnt;
        if (!n) continue;
        if (i == WII_GX_XF_POS) for (unsigned c = n; c < 3; c++) x->pscale[c] = 0.0f;
        if (i >= WII_GX_XF_SRC0 && i < WII_GX_XF_SRC0 + WII_PICA_TEXUNITS) for (unsigned c = n; c < 4; c++) x->us[i - WII_GX_XF_SRC0][c] = 0.0f;
    }
    /* at least one array: the PICA loads vertices only through attribute buffers (no position array: CPU path) */
    int arrays = 0;
    for (int i = 0; i < WII_GX_XF_INPUTS; i++) arrays += x->in[i].cnt != 0;
    P->xf_ok = arrays > 0;
    if (P->xf_ok && g_vc.on) vc_sign(P);
}

int wii_gx_xf_locate(WiiGxXfLoc* l, int (*get)(void* user, const char* name, int* count), void* user)
{
    int bad = 0, n = 0;
#define F(field, name, want) do { l->field = get(user, name, &n); if (l->field < 0 || n != (want)) bad++; } while (0)
    F(xfm, "xfm", WII_GX_XF_ROWS); F(proj, "proj", 4); F(pscale, "pscale", 1);
    F(csel, "csel", 1); F(cmat, "cmat", 1); F(casel, "casel", 1); F(cacst, "cacst", 1);
    F(b_xf, "b_xf", 1);
    l->b_fast = get(user, "b_fast", &n); l->b_skin = get(user, "b_skin", &n);
    if (l->b_skin < 0) l->b_fast = -1;
    for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
        char nm[16];
        snprintf(nm, sizeof nm, "u%ds", u); F(us[u], nm, 1);
        snprintf(nm, sizeof nm, "u%do", u); F(uo[u], nm, 1);
        snprintf(nm, sizeof nm, "u%dp", u); F(up[u], nm, 3);
        snprintf(nm, sizeof nm, "u%dk", u); F(uk[u], nm, 1);
        snprintf(nm, sizeof nm, "b_u%d", u); F(b_on[u], nm, 1);
        snprintf(nm, sizeof nm, "b_stq%d", u); F(b_stq[u], nm, 1);
        snprintf(nm, sizeof nm, "b_dual%d", u); F(b_dual[u], nm, 1);
        snprintf(nm, sizeof nm, "b_norm%d", u); F(b_norm[u], nm, 1);
    }
#undef F
    /* the short path's vectors lie over these, in this order (gx_xf.v.pica f_pos ..) */
    const int over[11] = {l->pscale, l->csel, l->cmat, l->casel, l->cacst, l->us[0], l->uo[0], l->up[0], l->up[0] + 1, l->up[0] + 2, l->uk[0]};
    for (int i = 0; i < 11; i++) if (over[i] != l->proj + 4 + i) l->b_fast = -1;
    return bad ? -1 : 0;
}

void wii_gx_xf_uniforms(const WiiGxXf* x, const WiiGxXfLoc* l, const float proj[4][4], float c[96][4], uint16_t* b)
{
    for (int r = 0; r < 4; r++)                  /* proj * view_clip (double, then float) */
        for (int k = 0; k < 4; k++) {
            double v = 0;
            for (int j = 0; j < 4; j++) v += (double)proj[r][j] * x->view_clip[j][k];
            c[l->proj + r][k] = (float)v;
        }
    memcpy(c[l->pscale], x->pscale, 16);
    memcpy(c[l->csel], x->csel, 16); memcpy(c[l->cmat], x->cmat, 16);
    memcpy(c[l->casel], x->casel, 16); memcpy(c[l->cacst], x->cacst, 16);
    uint16_t bv = (uint16_t)(*b | 1u << l->b_xf);
    if (l->b_fast >= 0) bv &= (uint16_t)~(1u << l->b_fast | 1u << l->b_skin);
    for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
        memcpy(c[l->us[u]], x->us[u], 16); memcpy(c[l->uo[u]], x->uo[u], 16);
        memcpy(c[l->up[u]], x->up[u], 48); memcpy(c[l->uk[u]], x->uk[u], 16);
#define B(field, on) do { if (on) bv |= (uint16_t)(1u << l->field[u]); else bv &= (uint16_t)~(1u << l->field[u]); } while (0)
        B(b_on, x->u_on[u]); B(b_stq, x->u_stq[u]); B(b_dual, x->u_dual[u]); B(b_norm, x->u_norm[u]);
#undef B
    }
    *b = bv;
}

static void plan_build(FastPlan* P, const Reader* rd)
{
    _Static_assert(sizeof *P % 4 == 0, "cleared as words");
    wii_words_zero(P, sizeof *P / 4);
    P->gen = g_vgen; P->rd = rd; P->fast = 1;
    draw_const();
    P->dc = G_dc;
    int has_col[2] = {0, 0};
    uint8_t pvtm[8] = {0};
    unsigned off = 0;
    for (int k = 0; k < rd->n; k++) {
        const Item* it = &rd->it[k];
        FastItem* fi = &P->it[P->nitems++];
        fi->kind = it->kind; fi->attr = it->attr; fi->off = (uint16_t)off;
        off += it->size;
        int arr = -1;
        switch (it->kind) {
        case IT_PNMTX: P->pvpn = 1; continue;
        case IT_TEXMTX: pvtm[it->attr & 7] = 1; continue;
        case IT_COL:
            if (it->fmt > 5) P->fast = 0;
            fi->f = it->fmt; fi->nb = COLOR_SIZE[it->fmt]; arr = 2 + it->attr; has_col[it->attr & 1] = 1;
            break;
        default: {                                /* POS, NRM, TEX: as read_vertex */
            const unsigned f = COMP_SIZE[it->fmt] ? it->fmt : 4, cs = COMP_SIZE[f];
            fi->f = (uint8_t)f;
            if (it->kind == IT_NRM) {
                fi->cnt = 3; fi->sc = f <= 1 ? 1.0f / 64.0f : 1.0f / 16384.0f; fi->nb = 3 * cs; arr = 1; P->has_nrm = 1;
            } else {
                fi->cnt = it->cnt; fi->sc = 1.0f / (float)(1u << it->shift); fi->nb = it->cnt * cs;
                if (it->kind == IT_POS) { arr = 0; P->has_pos = 1; } else { arr = 4 + it->attr; P->has_tex[it->attr & 7] = 1; }
            }
            break;
        }
        }
        fi->mode = it->desc == 1 ? 0 : it->desc == 2 ? 1 : 2;
        if (fi->mode) {
            fi->addr = G.cp[0xA0 + arr]; fi->stride = G.cp[0xB0 + arr];
            fi->base = fast_span(fi->addr, fi->stride, fi->nb, fi->mode == 1 ? 255 : 65535);
            fi->span_ok = fi->base != NULL;
            if (!fi->span_ok) P->need_span = 1;
        }
    }
    /* color: transform's channel loop without lights */
    const unsigned ncol = G.xf[0x1009] & 3;
    const int ch = G.map.ras_chan;
    if ((unsigned)ch >= ncol) P->col_zero = 1;
    else if (ch > 1) P->fast = 0;
    else {
        const uint32_t r0 = G.xf[0x100E + ch], r1 = G.xf[0x1010 + ch];
        P->ch = (uint8_t)ch;
        P->rgb_vtx = (r0 & 1) && has_col[ch]; P->a_vtx = (r1 & 1) && has_col[ch];
        regc(G.xf[0x100C + ch], P->mat);
        uint8_t amb[4];
        regc(G.xf[0x100A + ch], amb);
        for (int part = 0; part < 2; part++) {
            const uint32_t reg = part ? r1 : r0;
            if (!(reg & 2)) continue;
            if (((reg >> 2) & 15) | (((reg >> 11) & 15) << 4)) { P->fast = 0; continue; }   /* lights: the reference */
            P->lit[part] = 1; P->amb_vtx[part] = ((reg >> 6) & 1) && has_col[ch];
            for (int k = 0; k < 4; k++) {
                const float acc = amb[k] / 255.0f;
                P->amb_a[part][k] = acc < 0 ? 0 : acc > 1 ? 1 : acc;
            }
        }
    }
    P->ortho = (uint8_t)G_dc.ortho;
    P->mpos = &G.xfm[(G.xf[0x1018] & 63) * 4];
    /* texgen units */
    const unsigned dual = G.xf[0x1012] & 1;
    const uint32_t mi_a = G.xf[0x1018], mi_b = G.xf[0x1019];
    P->ntex = G.map.ntex;
    for (int u = 0; u < G.map.ntex && u < WII_PICA_TEXUNITS; u++) {
        FastUnit* U = &P->u[u];
        const unsigned i = G.map.unit_map_texcoord[u];
        if (i >= 8) { P->fast = 0; continue; }
        const uint32_t info = G.xf[0x1040 + i];
        const unsigned typ = (info >> 4) & 7, row = (info >> 7) & 31;
        if (typ != 0) { P->fast = 0; continue; }
        if (row == 0) U->src = FSRC_POS;
        else if (row == 1) { U->src = FSRC_NRM; P->need_nrm = 1; }
        else if (row >= 5 && row <= 12) { U->src = FSRC_TEX; U->texk = (uint8_t)(row - 5); }
        else { P->fast = 0; continue; }
        U->stq = (info >> 1) & 1; U->inform = (info >> 2) & 1;
        U->tc = (uint8_t)i; U->pvtm = pvtm[i];
        U->m = &G.xfm[(i < 4 ? (mi_a >> (6 + 6 * i)) & 63 : (mi_b >> (6 * (i - 4))) & 63) * 4];
        const uint32_t pinfo = G.xf[0x1050 + i];
        U->dual = (uint8_t)dual; U->norm = (pinfo >> 8) & 1;
        U->m2 = &G.xfm[0x500 + (pinfo & 63) * 4];
        U->ud0 = G.unit_div[u][0]; U->ud1 = G.unit_div[u][1];
        U->has_tx = G_dc.has_tx[u];
        if (U->has_tx) { U->tx0 = G_dc.txs[u][0]; U->tx1 = G_dc.txs[u][1]; }
    }
    for (int u = 0; u < P->ntex && u < WII_PICA_TEXUNITS; u++)
        if (P->u[u].src == FSRC_TEX && !P->has_tex[P->u[u].texk]) P->zero_tex[P->u[u].texk] = 1;
    /* the XF feature profile (g_xfp), as draw() counted it per draw before */
    {
        int pn = 0, tm = 0, lit = 0, posn = 0, col = 0;
        for (int k = 0; k < rd->n; k++) { pn |= rd->it[k].kind == IT_PNMTX; tm |= rd->it[k].kind == IT_TEXMTX; }
        for (unsigned c = 0; c < ncol && c < 2; c++)
            for (int part = 0; part < 2; part++) {
                const uint32_t reg = G.xf[0x100E + 2 * part + c];
                if ((reg & 2) && (((reg >> 2) & 15) | (((reg >> 11) & 15) << 4))) lit = 1;
            }
        for (int u = 0; u < G.map.ntex; u++) {
            const uint32_t info = G.xf[0x1040 + G.map.unit_map_texcoord[u]];
            const unsigned typ = (info >> 4) & 7, row = (info >> 7) & 31;
            if (typ == 0 && row <= 1) posn = 1;
            if (typ == 2 || typ == 3) col = 1;
        }
        const uint8_t x[9] = {1, (uint8_t)pn, (uint8_t)tm, (uint8_t)lit, (uint8_t)dual, (uint8_t)posn, (uint8_t)!G_dc.ortho,
                              (uint8_t)(G.map.ntex >= 2), (uint8_t)col};
        memcpy(P->xfp, x, sizeof x);
    }
    if (P->fast) xf_plan(P, mi_a, mi_b);
}

/* a number for the view (projection, viewport, picture's rectangle): the same one when it comes back */
static uint32_t view_id(void)
{
    static struct { uint32_t w[17], id; } v[16];
    static uint32_t gen, id, serial, next;
    if (gen == g_view_gen && id) return id;
    uint32_t w[17];
    memcpy(w, &G.xf[0x101A], 13 * 4);            /* 0x101A - 0x1026 */
    w[13] = (uint32_t)G.rect_x; w[14] = (uint32_t)G.rect_y; w[15] = (uint32_t)G.rect_w; w[16] = (uint32_t)G.rect_h;
    gen = g_view_gen;
    for (int i = 0; i < 16; i++) if (v[i].id && wii_words_same(v[i].w, w, 17)) return id = v[i].id;
    const unsigned k = next++ % 16;
    memcpy(v[k].w, w, sizeof w);
    return id = v[k].id = ++serial;
}
static void plans_reset(void) { memset(g_plans, 0, sizeof g_plans); memset(g_plan_set, 0, sizeof g_plan_set); g_plan_now = &g_plan_none; }
static void plan_get(const Reader* rd)           /* g_plan and G_dc for the registers as they are */
{
    uint32_t w[PLAN_KEY]; unsigned n = 0;
    for (int i = 0; i < 5; i++) w[n++] = rd->key[i];
    w[n++] = view_id(); w[n++] = (uint32_t)G.map.ras_chan; w[n++] = (uint32_t)G.map.ntex | (uint32_t)(g_vc.on != 0) << 8;
    w[n++] = G.xf[0x1018]; w[n++] = G.xf[0x1019];
    for (unsigned a = 0x1009; a <= 0x1012; a++) w[n++] = G.xf[a];
    for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
        const WiiGxTex* t = G.st.tex[u].tex;
        w[n++] = t ? (uint32_t)t->iw | (uint32_t)t->ih << 16 : 0; w[n++] = t ? (uint32_t)t->w | (uint32_t)t->h << 16 : 0;
        if (u >= G.map.ntex) continue;
        const unsigned i = G.map.unit_map_texcoord[u];
        w[n++] = i; memcpy(w + n, G.unit_div[u], 8); n += 2;
        if (i < 8) { w[n++] = G.xf[0x1040 + i]; w[n++] = G.xf[0x1050 + i]; }
    }
    for (int k = 0; k < rd->n; k++) {
        const Item* it = &rd->it[k];
        if (it->desc < 2 || it->kind == IT_PNMTX || it->kind == IT_TEXMTX) continue;
        const int arr = it->kind == IT_POS ? 0 : it->kind == IT_NRM ? 1 : it->kind == IT_COL ? 2 + it->attr : 4 + it->attr;
        w[n++] = G.cp[0xA0 + arr]; w[n++] = G.cp[0xB0 + arr];
    }
    const uint32_t h = wii_words_hash(n, w, n), set = (h ^ h >> 11 ^ h >> 22) % PLAN_SETS;
    uint32_t *const tag = g_plan_set[set].tag, *const used = g_plan_set[set].used;
    g_plan_clock++;
    int old = 0;
    for (int i = 0; i < 4; i++) {
        PlanEnt* e = &g_plans[set][i];
        if (tag[i] == h && e->n == n && wii_words_same(e->key, w, n)) {
            used[i] = g_plan_clock; g_plan_now = &e->p;
            e->p.gen = g_vgen; e->p.rd = rd; G_dc = e->p.dc; g_dc_view = g_view_gen;
            G.stats.plan_hits++;
            return;
        }
        if ((int32_t)(used[i] - used[old]) < 0) old = i;
    }
    PlanEnt* e = &g_plans[set][old];
    g_plan_now = &e->p; tag[old] = h; used[old] = g_plan_clock;
    plan_build(&e->p, rd);
    e->n = n; memcpy(e->key, w, n * 4u);
    G.stats.plan_builds++;
}

/* n components of format f (constant after inlining) per vertex from FS.src, scaled as read_vertex does, into
 * o (ostr floats per vertex; components cnt..ostr-1 are 0) */
static inline __attribute__((always_inline)) void fast_conv(unsigned n, unsigned f, unsigned cnt, unsigned ostr, float sc, float* o)
{
    const unsigned cs = COMP_SIZE[f];
    for (unsigned k = 0; k < n; k++, o += ostr) {
        const uint8_t* s = FS.src[k];
        for (unsigned j = 0; j < cnt; j++) {
            float x = comp_val(s + j * cs, f);
            if (f != 4) x *= sc;
            o[j] = x;
        }
        for (unsigned j = cnt; j < ostr; j++) o[j] = 0.0f;
    }
}

/* one attribute of the n vertices of FS.vp into FS */
static void fast_item(const FastItem* it, const uint8_t* base, unsigned n)
{
    const unsigned off = it->off;
    const uint8_t* const* vp = FS.vp;
    if (it->kind == IT_PNMTX) { for (unsigned k = 0; k < n; k++) FS.pn[k] = vp[k][off]; return; }
    if (it->kind == IT_TEXMTX) { uint8_t* o = FS.tm[it->attr & 7]; for (unsigned k = 0; k < n; k++) o[k] = vp[k][off]; return; }
    const uint8_t** src = FS.src;
    const uint32_t st = it->stride;
    if (it->mode == 0) for (unsigned k = 0; k < n; k++) src[k] = vp[k] + off;
    else if (it->mode == 1) for (unsigned k = 0; k < n; k++) src[k] = base + (size_t)vp[k][off] * st;
    else for (unsigned k = 0; k < n; k++) src[k] = base + (size_t)be16(vp[k] + off) * st;
    const float sc = it->sc;
    switch (it->kind) {
    case IT_POS: {
        float* o = &FS.pos[0][0];
#define FAST_POS(F) do { if (it->cnt == 3) fast_conv(n, F, 3, 3, sc, o); else fast_conv(n, F, 2, 3, sc, o); } while (0)
        switch (it->f) { case 0: FAST_POS(0); break; case 1: FAST_POS(1); break; case 2: FAST_POS(2); break;
                         case 3: FAST_POS(3); break; default: FAST_POS(4); break; }
#undef FAST_POS
        break;
    }
    case IT_NRM: {
        float* o = &FS.nrm[0][0];
        switch (it->f) { case 0: fast_conv(n, 0, 3, 3, sc, o); break; case 1: fast_conv(n, 1, 3, 3, sc, o); break;
                         case 2: fast_conv(n, 2, 3, 3, sc, o); break; case 3: fast_conv(n, 3, 3, 3, sc, o); break;
                         default: fast_conv(n, 4, 3, 3, sc, o); break; }
        break;
    }
    case IT_TEX: {
        float* o = &FS.tex[it->attr & 7][0][0];
#define FAST_TEX(F) do { if (it->cnt == 2) fast_conv(n, F, 2, 2, sc, o); else fast_conv(n, F, 1, 2, sc, o); } while (0)
        switch (it->f) { case 0: FAST_TEX(0); break; case 1: FAST_TEX(1); break; case 2: FAST_TEX(2); break;
                         case 3: FAST_TEX(3); break; default: FAST_TEX(4); break; }
#undef FAST_TEX
        break;
    }
    case IT_COL: {
        uint8_t (*o)[4] = FS.col[it->attr & 1];
        if (it->f == 5) for (unsigned k = 0; k < n; k++) memcpy(o[k], src[k], 4);
        else if (it->f == 1 || it->f == 2)
            for (unsigned k = 0; k < n; k++) { o[k][0] = src[k][0]; o[k][1] = src[k][1]; o[k][2] = src[k][2]; o[k][3] = 255; }
        else for (unsigned k = 0; k < n; k++) color_bytes(it->f, src[k], o[k]);
        break;
    }
    }
}

/* transform's position part for n vertices */
static inline __attribute__((always_inline)) void fast_pos_pass(const FastPlan* P, unsigned n, WiiPicaVtx* o, const int ortho, const int pvpn)
{
    const DrawConst* d = &P->dc;
    const float p0 = d->p0, p1 = d->p1, p2 = d->p2, p3 = d->p3, p4 = d->p4, p5 = d->p5;
    const float sx = d->sx, sy = d->sy, sz = d->sz, oz = d->oz, ax = d->ax, ay = d->ay, kx = d->kx, ky = d->ky;
    float m[12];
    memcpy(m, P->mpos, sizeof m);
    for (unsigned k = 0; k < n; k++) {
        if (pvpn) memcpy(m, &G.xfm[FS.pn[k] * 4], sizeof m);
        const float x = FS.pos[k][0], y = FS.pos[k][1], z = FS.pos[k][2], w = 1.0f;
        const float v0 = m[0] * x + m[1] * y + m[2] * z + m[3] * w;
        const float v1 = m[4] * x + m[5] * y + m[6] * z + m[7] * w;
        const float v2 = m[8] * x + m[9] * y + m[10] * z + m[11] * w;
        float cx, cy, cz, cw;
        if (ortho) { cx = p0 * v0 + p1; cy = p2 * v1 + p3; cz = p4 * v2 + p5; cw = 1.0f; }
        else { cx = p0 * v0 + p1 * v2; cy = p2 * v1 + p3 * v2; cz = p4 * v2 + p5; cw = -v2; }
        o[k].pos[0] = kx * (cx * sx + cw * ax) - cw;
        o[k].pos[1] = cw - ky * (cy * sy + cw * ay);
        o[k].pos[2] = -(cz * sz + cw * oz) / 16777215.0f;
        o[k].pos[3] = cw;
    }
}

/* transform's lit component without lights: material * clamped ambient, rounded */
static inline uint8_t fast_amb(uint8_t mat, float a) { return (uint8_t)(int)(mat * a + 0.5f); }
static inline float fast_amb_a(uint8_t amb) { const float acc = amb / 255.0f; return acc < 0 ? 0 : acc > 1 ? 1 : acc; }

static void fast_col_pass(const FastPlan* P, unsigned n, WiiPicaVtx* o)
{
    if (P->col_zero) { for (unsigned k = 0; k < n; k++) memset(o[k].col, 0, 4); return; }
    const uint8_t (*vc)[4] = (const uint8_t (*)[4])FS.col[P->ch];
    if (!P->lit[0] && !P->lit[1]) {
        for (unsigned k = 0; k < n; k++) {
            const uint8_t* rgb = P->rgb_vtx ? vc[k] : P->mat;
            const uint8_t* a = P->a_vtx ? vc[k] : P->mat;
            o[k].col[0] = rgb[0]; o[k].col[1] = rgb[1]; o[k].col[2] = rgb[2]; o[k].col[3] = a[3];
        }
        return;
    }
    for (unsigned k = 0; k < n; k++) {
        const uint8_t* rgb = P->rgb_vtx ? vc[k] : P->mat;
        const uint8_t* a = P->a_vtx ? vc[k] : P->mat;
        uint8_t c[4] = {rgb[0], rgb[1], rgb[2], a[3]};
        if (P->lit[0])
            for (int j = 0; j < 3; j++) c[j] = fast_amb(rgb[j], P->amb_vtx[0] ? fast_amb_a(vc[k][j]) : P->amb_a[0][j]);
        if (P->lit[1]) c[3] = fast_amb(a[3], P->amb_vtx[1] ? fast_amb_a(vc[k][3]) : P->amb_a[1][3]);
        memcpy(o[k].col, c, 4);
    }
}

/* transform's texgen for unit u of n vertices (texgen type 0); the configuration is constant after inlining */
static inline __attribute__((always_inline)) void fast_tex_pass(const FastUnit* U, unsigned u, unsigned n, WiiPicaVtx* o,
    const int src, const int stq, const int inform, const int dual, const int norm, const int pvtm)
{
    float m[12] = {0}, m2[12] = {0};
    if (!pvtm) memcpy(m, U->m, (stq ? 12 : 8) * sizeof(float));
    if (dual) memcpy(m2, U->m2, sizeof m2);
    const float ud0 = U->ud0, ud1 = U->ud1, tx0 = U->tx0, tx1 = U->tx1;
    const int has_tx = U->has_tx;
    const float (*tex)[2] = (const float (*)[2])FS.tex[U->texk];
    const uint8_t* tmv = FS.tm[U->tc];
    for (unsigned k = 0; k < n; k++) {
        if (pvtm) memcpy(m, &G.xfm[tmv[k] * 4], (stq ? 12 : 8) * sizeof(float));
        float i0, i1, i2;
        if (src == FSRC_POS) { i0 = FS.pos[k][0]; i1 = FS.pos[k][1]; i2 = FS.pos[k][2]; }
        else if (src == FSRC_NRM) { i0 = FS.nrm[k][0]; i1 = FS.nrm[k][1]; i2 = FS.nrm[k][2]; }
        else { i0 = tex[k][0]; i1 = tex[k][1]; i2 = 1.0f; }
        if (!inform) i2 = 1.0f;
        const float i3 = 1.0f;
        float r0 = m[0] * i0 + m[1] * i1 + m[2] * i2 + m[3] * i3;
        float r1 = m[4] * i0 + m[5] * i1 + m[6] * i2 + m[7] * i3;
        float r2 = stq ? m[8] * i0 + m[9] * i1 + m[10] * i2 + m[11] * i3 : 1.0f;
        if (dual) {
            if (norm) {
                float l = sqrtf(r0 * r0 + r1 * r1 + r2 * r2); if (l < 1e-9f) l = 1e-9f;
                r0 /= l; r1 /= l; r2 /= l;
            }
            const float a = m2[0] * r0 + m2[1] * r1 + m2[2] * r2 + m2[3] * 1.0f;
            const float b = m2[4] * r0 + m2[5] * r1 + m2[6] * r2 + m2[7] * 1.0f;
            const float c = m2[8] * r0 + m2[9] * r1 + m2[10] * r2 + m2[11] * 1.0f;
            r0 = a; r1 = b; r2 = c;
        }
        const float q = fabsf(r2) > 1e-9f ? r2 : 1e-9f;
        float s = r0 / q, t = r1 / q;
        s *= ud0; t *= ud1;
        if (has_tx) { s *= tx0; t *= tx1; }
        o[k].tc[u][0] = s; o[k].tc[u][1] = t;
    }
}

static __attribute__((noinline)) void fast_tex_general(const FastUnit* U, unsigned u, unsigned n, WiiPicaVtx* o)
{
    fast_tex_pass(U, u, n, o, U->src, U->stq, U->inform, U->dual, U->norm, U->pvtm);
}

/* the unit configurations of the game's dumps get loops of their own, every other one the general loop */
#define FAST_TEX_KEY(src, stq, inform, dual, norm, pvtm) ((src) | (stq) << 2 | (inform) << 3 | (dual) << 4 | (norm) << 5 | (pvtm) << 6)
#define FAST_TEX_CASE(src, stq, inform, dual, norm, pvtm) \
    case FAST_TEX_KEY(src, stq, inform, dual, norm, pvtm): fast_tex_pass(U, u, n, o, src, stq, inform, dual, norm, pvtm); break;
static void fast_tex_unit(const FastUnit* U, unsigned u, unsigned n, WiiPicaVtx* o)
{
    switch (FAST_TEX_KEY(U->src, U->stq, U->inform, U->dual, U->norm, U->pvtm)) {
    FAST_TEX_CASE(FSRC_NRM, 1, 1, 1, 1, 0)
    FAST_TEX_CASE(FSRC_TEX, 0, 0, 1, 0, 0)
    FAST_TEX_CASE(FSRC_NRM, 1, 1, 1, 1, 1)
    FAST_TEX_CASE(FSRC_TEX, 0, 0, 1, 0, 1)
    FAST_TEX_CASE(FSRC_POS, 1, 1, 1, 0, 0)
    default: fast_tex_general(U, u, n, o); break;
    }
}

/* The run's vertices (the segments in order) into out through the fast path. 0 if an indexed array of the run is
 * not wholly in RAM (nothing written then: the reference takes the run). */
static int fast_vertices(const FastPlan* P, const DrawSeg* seg, int ns, WiiPicaVtx* out)
{
    const unsigned size = (unsigned)P->rd->size;
    const uint8_t* base[20];
    for (int i = 0; i < P->nitems; i++) {
        const FastItem* it = &P->it[i];
        base[i] = it->base;
        if (it->mode && !it->span_ok) {          /* only the run's indices */
            unsigned mx = 0;
            for (int s = 0; s < ns; s++) {
                const uint8_t* q = seg[s].p + it->off;
                for (unsigned k = 0; k < seg[s].count; k++, q += size) { const unsigned x = it->mode == 1 ? q[0] : be16(q); if (x > mx) mx = x; }
            }
            if (!(base[i] = fast_span(it->addr, it->stride, it->nb, mx))) return 0;
        }
    }
    int si = 0; unsigned sk = 0;                 /* the next vertex: segment, vertex in it */
    for (WiiPicaVtx* o = out;; ) {
        unsigned n = 0;
        while (n < FAST_CHUNK && si < ns) {
            if (sk == seg[si].count) { si++; sk = 0; continue; }
            FS.vp[n++] = seg[si].p + (size_t)sk++ * size;
        }
        if (!n) break;
        if (!P->has_pos) memset(FS.pos, 0, n * sizeof FS.pos[0]);                 /* read_vertex's defaults */
        if (P->need_nrm && !P->has_nrm) for (unsigned k = 0; k < n; k++) { FS.nrm[k][0] = 0; FS.nrm[k][1] = 0; FS.nrm[k][2] = 1; }
        for (int t = 0; t < 8; t++) if (P->zero_tex[t]) memset(FS.tex[t], 0, n * sizeof FS.tex[t][0]);
        for (int i = 0; i < P->nitems; i++) fast_item(&P->it[i], base[i], n);
        if (P->ortho) { if (P->pvpn) fast_pos_pass(P, n, o, 1, 1); else fast_pos_pass(P, n, o, 1, 0); }
        else { if (P->pvpn) fast_pos_pass(P, n, o, 0, 1); else fast_pos_pass(P, n, o, 0, 0); }
        fast_col_pass(P, n, o);
        for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
            if (u < P->ntex) fast_tex_unit(&P->u[u], (unsigned)u, n, o);
            else for (unsigned k = 0; k < n; k++) o[k].tc[u][0] = o[k].tc[u][1] = 0.0f;
        }
        o += n;
    }
    return 1;
}

/* wii_gx_opt_vtx_check: the cached plan against a fresh one; the fast path's vertices against the reference */
static void vtx_check(const Reader* rd, const uint8_t* p, unsigned count, const WiiPicaVtx* got)
{
    static FastPlan fresh;
    plan_build(&fresh, rd);
    fresh.gen = g_plan.gen;
    if (memcmp(&fresh, &g_plan, sizeof fresh)) G.stats.plan_stale++;
    if (!got) return;
    for (unsigned k = 0; k < count; k++) {
        RawVtx rv; WiiPicaVtx ref;
        read_vertex(rd, p + (size_t)k * rd->size, &rv);
        transform(&rv, &ref);
        if (!memcmp(&ref, &got[k], sizeof ref)) continue;
        if (G.stats.vtx_check_bad < 8) {
            uint32_t a[11], b[11];
            memcpy(a, &ref, sizeof a); memcpy(b, &got[k], sizeof b);
            fprintf(stderr, "wii_gx: vtx check: frame %llu vertex %u of %u differs (reference / fast):", (unsigned long long)G.stats.frames, k, count);
            for (int w = 0; w < 11; w++) if (a[w] != b[w]) fprintf(stderr, " word %d %08X/%08X", w, a[w], b[w]);
            fprintf(stderr, "\n");
        }
        G.stats.vtx_check_bad++;
    }
}

/* Triangles of one GX draw (count vertices from base in G.tv) as indices into G.tv, appended at o. */
static unsigned seg_tris(unsigned prim, unsigned count)
{
    if (prim == 0x80 || prim == 0x88) return count / 4 * 2;
    if (prim == 0x90) return count / 3;
    return count >= 3 ? count - 2 : 0;
}
static uint16_t* seg_indices(uint16_t* o, unsigned prim, unsigned count, unsigned base)
{
    const unsigned b = base;
    if (prim == 0x80 || prim == 0x88) {
        for (unsigned i = 0; i + 3 < count; i += 4) { *o++ = (uint16_t)(b + i); *o++ = (uint16_t)(b + i + 1); *o++ = (uint16_t)(b + i + 2); *o++ = (uint16_t)(b + i); *o++ = (uint16_t)(b + i + 2); *o++ = (uint16_t)(b + i + 3); }
    } else if (prim == 0x90) {
        for (unsigned i = 0; i + 2 < count; i += 3) { *o++ = (uint16_t)(b + i); *o++ = (uint16_t)(b + i + 1); *o++ = (uint16_t)(b + i + 2); }
    } else if (prim == 0x98) {
        for (unsigned i = 0; i + 2 < count; i++) {               /* every second one the other way round: all are wound as the first (culling) */
            *o++ = (uint16_t)(b + i); *o++ = (uint16_t)(b + i + 1 + (i & 1)); *o++ = (uint16_t)(b + i + 2 - (i & 1));
        }
    } else {
        for (unsigned i = 1; i + 1 < count; i++) { *o++ = (uint16_t)b; *o++ = (uint16_t)(b + i); *o++ = (uint16_t)(b + i + 1); }
    }
    return o;
}

/* A run: consecutive GX draws of one vertex format with no other command between them (run() gathers them), so one
 * state, one plan, one pass over all their vertices and one backend draw with every triangle in the same order as
 * one draw at a time (the world map: ~56 draws of ~7 vertices per run, 2026-12-13). Lines and points draw nothing. */
#define RUN_SEGS 64
#define RUN_VERTS 8192u                          /* a run grows to this many vertices (one draw alone may be bigger) */

/* sampled time split: *tp = the clock at the last phase boundary (0: not timed) */
static inline void prof_mark(uint64_t* tp, int ph, uint64_t minus)
{
    if (!*tp) return;
    const uint64_t n = wii_gx_clock(), d = n - *tp - minus;
    G.stats.prof_raw[ph] += d > g_prof_read ? d - g_prof_read : 0;
    *tp = n;
}

/* ---------------------------------------------------------------- GPU transform: per run
 * One input array of the run: the item's element of every vertex (segments in order) converted (XC_*) into o. */
static inline __attribute__((always_inline)) void xf_loop(const DrawSeg* seg, int ns, unsigned size, unsigned off,
    const uint8_t* base, uint32_t st, uint8_t* o, const unsigned ost, const int mode, const int conv, const unsigned cnt, const unsigned f)
{
    for (int s = 0; s < ns; s++) {
        const uint8_t* vp = seg[s].p + off;
        for (unsigned k = 0, n = seg[s].count; k < n; k++, vp += size, o += ost) {
            const uint8_t* e = mode == 0 ? vp : mode == 1 ? base + (size_t)vp[0] * st : base + (size_t)be16(vp) * st;
            switch (conv) {
            case XC_F32:
                for (unsigned c = 0; c < cnt; c++) { const uint32_t w = be32(e + 4 * c); memcpy(o + 4 * c, &w, 4); }
                break;
            case XC_S16: case XC_U16X:
                for (unsigned c = 0; c < cnt; c++) { const uint16_t h = (uint16_t)(be16(e + 2 * c) ^ (conv == XC_U16X ? 0x8000u : 0u)); memcpy(o + 2 * c, &h, 2); }
                break;
            case XC_U16F:
                for (unsigned c = 0; c < cnt; c++) { const float x = (float)be16(e + 2 * c); memcpy(o + 4 * c, &x, 4); }
                break;
            case XC_B8:
                o[0] = e[0]; o[1] = cnt > 1 ? e[1] : 0; o[2] = cnt > 2 ? e[2] : 0; o[3] = 0;
                break;
            default:                                 /* XC_COL: RGBA8 as read_vertex has it */
                if (f == 5) memcpy(o, e, 4);
                else if (f == 1 || f == 2) { o[0] = e[0]; o[1] = e[1]; o[2] = e[2]; o[3] = 255; }
                else color_bytes(f, e, o);
                break;
            }
        }
    }
}

#define XF_LOOP(CONV, CNT, F) do { \
    if (fi->mode == 0) xf_loop(seg, ns, size, fi->off, NULL, 0, o, ost, 0, CONV, CNT, F); \
    else if (fi->mode == 1) xf_loop(seg, ns, size, fi->off, base, fi->stride, o, ost, 1, CONV, CNT, F); \
    else xf_loop(seg, ns, size, fi->off, base, fi->stride, o, ost, 2, CONV, CNT, F); } while (0)
static void xf_gather(const FastItem* fi, unsigned conv, const DrawSeg* seg, int ns, unsigned size, const uint8_t* base, uint8_t* o, unsigned ost)
{
    const unsigned cnt = fi->cnt;
    switch (conv) {
    case XC_F32: if (cnt == 3) XF_LOOP(XC_F32, 3, 0); else if (cnt == 2) XF_LOOP(XC_F32, 2, 0); else XF_LOOP(XC_F32, 1, 0); break;
    case XC_S16: if (cnt == 3) XF_LOOP(XC_S16, 3, 0); else if (cnt == 2) XF_LOOP(XC_S16, 2, 0); else XF_LOOP(XC_S16, 1, 0); break;
    case XC_U16X: if (cnt == 2) XF_LOOP(XC_U16X, 2, 0); else XF_LOOP(XC_U16X, 1, 0); break;
    case XC_U16F: if (cnt == 3) XF_LOOP(XC_U16F, 3, 0); else if (cnt == 2) XF_LOOP(XC_U16F, 2, 0); else XF_LOOP(XC_U16F, 1, 0); break;
    case XC_B8: if (cnt == 3) XF_LOOP(XC_B8, 3, 0); else if (cnt == 2) XF_LOOP(XC_B8, 2, 0); else XF_LOOP(XC_B8, 1, 0); break;
    default: if (fi->f == 5) XF_LOOP(XC_COL, 4, 5); else XF_LOOP(XC_COL, 4, fi->f); break;
    }
}
#undef XF_LOOP

/* WiiGxXf nrm_unit: the normals just gathered (raw * sc) have length 1 */
static int xf_nrm_unit(const WiiGxXfInput* in, const uint8_t* data, unsigned n, float sc)
{
    if (in->cnt < 3) return 0;
    const float k = sc * sc, lo = 1.0f - WII_GX_NRM_TOL, hi = 1.0f + WII_GX_NRM_TOL;
    const uint8_t* p = data + in->off;
    float mn = 1.0f, mx = 1.0f;
    for (unsigned i = 0; i < n; i++, p += in->stride) {
        float a, b, c;
        if (in->fmt == WII_GX_XF_SHORT) { const int16_t* q = (const int16_t*)(const void*)p; a = q[0]; b = q[1]; c = q[2]; }
        else if (in->fmt == WII_GX_XF_BYTE) { const int8_t* q = (const int8_t*)p; a = q[0]; b = q[1]; c = q[2]; }
        else if (in->fmt == WII_GX_XF_FLOAT) { const float* q = (const float*)(const void*)p; a = q[0]; b = q[1]; c = q[2]; }
        else return 0;
        const float l = (a * a + b * b + c * c) * k;
        if (!(l >= lo)) return 0;                /* also NaN */
        if (l < mn) mn = l;
        if (l > mx) mx = l;
    }
    return mn >= lo && mx <= hi;
}
/* WiiGxXf box: of the positions just gathered */
static void xf_box(const WiiGxXfInput* in, const uint8_t* data, unsigned n, float box[6])
{
    float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
    for (unsigned c = 0; c < in->cnt && c < 3; c++) {
        const uint8_t* p = data + in->off;
        float a = 0, b = 0;
        if (in->fmt == WII_GX_XF_FLOAT) {
            for (unsigned i = 0; i < n; i++, p += in->stride) {
                const float v = ((const float*)(const void*)p)[c];
                if (!i) a = b = v;
                if (v < a) a = v;
                if (v > b) b = v;
                if (v != v) { a = -1e30f; b = 1e30f; break; }      /* NaN: never outside */
            }
        } else {
            int l = 0x7FFFFFFF, h = -0x7FFFFFFF;
            for (unsigned i = 0; i < n; i++, p += in->stride) {
                const int v = in->fmt == WII_GX_XF_SHORT ? ((const int16_t*)(const void*)p)[c] : in->fmt == WII_GX_XF_BYTE ? ((const int8_t*)p)[c] : p[c];
                if (v < l) l = v;
                if (v > h) h = v;
            }
            a = (float)l; b = (float)h;
        }
        lo[c] = a; hi[c] = b;
    }
    for (int c = 0; c < 3; c++) { box[c] = lo[c]; box[3 + c] = hi[c]; }
}

/* the matrix rows of every vertex: the fixed rows with the per-vertex PNMTX / TEXMTX bytes put in; 0 if a row index is
 * past 63 (outside the uniform mirror: the CPU path then) */
static int xf_rows(const FastPlan* P, const DrawSeg* seg, int ns, unsigned size, uint8_t* o, unsigned ost, uint8_t* nrm_same)
{
    uint8_t fixed[4]; int on[4]; unsigned off[4];
    int na = 0, nb = 0, nc = 0;                  /* the rows of the units that normalise: equal in every vertex? */
    for (int u = 0; u < WII_PICA_TEXUNITS; u++) if (P->xf.u_on[u] && P->xf.u_norm[u]) { if (!na) na = nb = nc = 1 + u; else if (nb == na) nb = nc = 1 + u; else nc = 1 + u; }
    for (int c = 0; c < 4; c++) {
        fixed[c] = (uint8_t)P->xf.in[WII_GX_XF_IDX].fixed[c];
        on[c] = P->xf_idx_item[c] >= 0;
        off[c] = on[c] ? P->it[P->xf_idx_item[c]].off : 0;
    }
    unsigned acc = 0, differ = 0;
    for (int s = 0; s < ns; s++) {
        const uint8_t* vp = seg[s].p;
        for (unsigned k = 0; k < seg[s].count; k++, vp += size, o += ost) {
            for (int c = 0; c < 4; c++) { o[c] = on[c] ? vp[off[c]] : fixed[c]; acc |= o[c]; }
            differ |= (unsigned)(o[na] ^ o[nb]) | (unsigned)(o[na] ^ o[nc]);
        }
    }
    *nrm_same = !differ;
    return !(acc & 0xC0);
}

/* bytes of the run's vertex data; sets in[].off, in[].stride */
int wii_gx_opt_together = 1;
static unsigned xf_offsets(FastPlan* P, unsigned total)
{
    WiiGxXf* x = &P->xf;
    unsigned bytes = 0, rec = 0;
    if (wii_gx_opt_together) {
        for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
            WiiGxXfInput* in = &x->in[i];
            if (!in->cnt) continue;
            in->off = rec; rec += in->size;
        }
        for (int i = 0; i < WII_GX_XF_INPUTS; i++) if (x->in[i].cnt) x->in[i].stride = (uint8_t)rec;       /* at most 6 x 16 */
        return (rec * total + 15u) & ~15u;
    }
    for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
        WiiGxXfInput* in = &x->in[i];
        if (!in->cnt) continue;
        in->stride = in->size;
        if (P->xf_share[i] >= 0) { in->off = x->in[P->xf_share[i]].off; continue; }
        in->off = bytes;
        bytes += (in->size * total + 15u) & ~15u;
    }
    return bytes;
}

/* ---------------------------------------------------------------- work that changes nothing: runs without effect (state_dead above) */
static unsigned prim_known(const FastPlan* P)                            /* bits of the vertex colour that hold for every vertex */
{
    if (!P->fast) return 0;
    if (P->col_zero) return Z_RGB | Z_A;
    unsigned k = 0;
    if (!P->rgb_vtx && !P->lit[0]) k |= known_of(P->mat) & (Z_RGB | O_RGB);
    if (!P->a_vtx) {
        if (P->mat[3] == 0) k |= Z_A;
        else if (!P->lit[1] && P->mat[3] == 255) k |= O_A;
        else if (P->lit[1] && !P->amb_vtx[1] && P->amb_a[1][3] == 0.0f) k |= Z_A;
    }
    return k;
}
/* A run that changes nothing where one of its textures is read outside its part: a rectangle on the screen is kept to where it reads the
 * part (the scissor, for this run). 1: nowhere */
static int run_cut(const DrawSeg* seg, int ns, unsigned total)
{
    if (total != 4 || ns != 1 || !g_plan.fast || !(seg[0].prim == 0x80 || seg[0].prim == 0x88 || seg[0].prim == 0x98 || seg[0].prim == 0xA0)) return 0;
    int u = 0;
    while (u < G.st.ntex && !(G.st.tex[u].tex && G.st.tex[u].tex->part)) u++;
    if (u >= G.st.ntex) return 0;
    WiiPicaVtx v[4];
    if (!fast_vertices(&g_plan, seg, ns, v)) return 0;
    const WiiGxTex* t = G.st.tex[u].tex;
    const float part[2][2] = {{(float)t->part_x0 - 4, (float)t->part_x1 + 4}, {(float)t->part_y0 - 4, (float)t->part_y1 + 4}};     /* the linear filter, twice, in an EFB of half the size */
    int16_t* const sc[2][2] = {{&G.st.sc_x0, &G.st.sc_x1}, {&G.st.sc_y0, &G.st.sc_y1}};
    int lim[2][2];
    for (int a = 0; a < 2; a++) {                /* x with s, y with t: linear, the same at both ends of the other axis */
        float at[2] = {0, 0}, tc[2] = {0, 0};
        int have = 0;
        for (int i = 0; i < 4; i++) {
            if (v[i].pos[3] != 1.0f) return 0;
            const float p = a ? (float)G.rect_y + (1.0f - v[i].pos[1]) * 0.5f * (float)G.rect_h : (float)G.rect_x + (v[i].pos[0] + 1.0f) * 0.5f * (float)G.rect_w;
            const float c = v[i].tc[u][a] * (float)(a ? t->h : t->w);
            int k = 0;
            while (k < have && fabsf(at[k] - p) > 0.01f) k++;
            if (k == have) { if (have == 2) return 0; at[have] = p; tc[have++] = c; }
            else if (fabsf(tc[k] - c) > 0.01f) return 0;
        }
        const float n = (float)(a ? t->ih : t->iw);
        if (have != 2 || fabsf(tc[1] - tc[0]) < 1e-3f || tc[0] < -0.01f || tc[1] < -0.01f || tc[0] > n + 0.01f || tc[1] > n + 0.01f) return 0;    /* (no repeats) */
        const float d = (at[1] - at[0]) / (tc[1] - tc[0]), e0 = at[0] + (part[a][0] - tc[0]) * d, e1 = at[0] + (part[a][1] - tc[0]) * d;
        lim[a][0] = 2 * (int)floorf(fminf(e0, e1) * 0.5f); lim[a][1] = 2 * (int)ceilf(fmaxf(e0, e1) * 0.5f);
        if (lim[a][0] < *sc[a][0]) lim[a][0] = *sc[a][0];
        if (lim[a][1] > *sc[a][1]) lim[a][1] = *sc[a][1];
        if (lim[a][0] >= lim[a][1]) return 1;
    }
    for (int a = 0; a < 2; a++) { *sc[a][0] = (int16_t)lim[a][0]; *sc[a][1] = (int16_t)lim[a][1]; }
    G.state_dirty = 1;                           /* the next run has its own scissor again */
    G.stats.runs_cut++;
    return 0;
}
#define DEAD_VERTS 64u                           /* runs of at most so many vertices: looked whether all have alpha 0 */
static int run_dead(const Reader* rd, const DrawSeg* seg, int ns, unsigned total)
{
    const FastPlan* P = &g_plan;
    const unsigned k = prim_known(P);
    if (state_dead(&G.st, k, 0)) return 1;
    if (state_dead(&G.st, k, 1) && run_cut(seg, ns, total)) return 1;
    if (!P->fast || !P->a_vtx || (k & Z_A) || total > DEAD_VERTS || !state_dead(&G.st, k | Z_A, 0)) return 0;
    for (int i = 0; i < ns; i++)
        for (unsigned n = 0; n < seg[i].count; n++) {
            RawVtx v;
            read_vertex(rd, seg[i].p + (size_t)n * (size_t)rd->size, &v);
            if (v.col[P->ch & 1][3]) return 0;
        }
    return 1;
}

/* 2. Runs beside the picture (scissor below the rows that are shown): held back until a copy reads them. The copy is not made if the same
 * runs with the same textures on the same ground made its texture, and what the clear after it wipes out is never drawn. */
#define HELD_MOST 96
#define HELD_VERTS 64u
#define SIDE_BOXES 128
#define MASK_VERTS 1024u
typedef struct Held {
    WiiPicaState st; WiiGxXf x;
    const uint8_t* data; const uint16_t* idx; unsigned total, nidx;
    float rows[WII_GX_XF_ROWS][4];               /* the matrix rows it reads (reads), where they stand in G.xfm */
    uint32_t reads[3];
    int x0, y0, x1, y1;                          /* the pixels it can touch */
    uint64_t h;                                  /* everything they depend on */
    uint8_t drawn, gone;                         /* the GPU has it; held_cleared */
    uint8_t rect, solid_rgb, solid_a;            /* a rectangle that fills its pixels / what was there does not shine through: colour, alpha */
} Held;
static Held* g_held_mem; static Held* g_held[HELD_MOST]; static int g_nheld;      /* the first g_nheld in order; an entry has 2 KB and is never moved */
static int g_box_full;                           /* ... it fills all of g_box */
static int g_box_ok, g_box[4];                   /* of the run about to be sent (run_box) */
static struct SideBox { uint64_t key; int box[4]; uint8_t ok, full; } g_sidebox[SIDE_BOXES];     /* side_box */
static void skip_reset(void) { memset(g_sidebox, 0, sizeof g_sidebox); free(g_held_mem); g_held_mem = NULL; g_nheld = g_nleft = 0; efb_map_none(&g_now); efb_map_none(&g_meant); g_clr.left_out = 1; }

static void efb_drawn(EfbMap* m, const WiiPicaState* st, int x0, int y0, int x1, int y1)
{
    if (m == &g_meant && g_nleft) left_gone(x0, y0, x1, y1);
    if (st->write_rgb) efb_map_drawn(m, EFB_RGB, x0, y0, x1 - x0, y1 - y0);
    if (st->write_a) efb_map_drawn(m, EFB_A, x0, y0, x1 - x0, y1 - y0);
    if (st->zwrite) efb_map_drawn(m, EFB_Z, x0, y0, x1 - x0, y1 - y0);
}
static int g_alpha_box;                          /* g_box is that of the run that goes to the backend: it writes alpha alone, or has no name */
static void held_over(int x0, int y0, int x1, int y1);
static void efb_drawn_here(void)                 /* a run in state G.st goes to the backend: anywhere in its scissor */
{
    static struct { int16_t sc[4]; uint8_t w[3]; } last;                 /* the scene's hundreds of runs: once */
    if (!wii_gx_opt_skip) return;
    const WiiPicaState* st = &G.st;
    const int16_t sc[4] = {st->sc_x0, st->sc_y0, st->sc_x1, st->sc_y1};
    if (g_nheld && st->sc_y1 > G.rect_y + G.rect_h) { if (g_alpha_box) held_over(g_box[0], g_box[1], g_box[2], g_box[3]); else held_over(sc[0], sc[1], sc[2], sc[3]); }
    if (g_alpha_box) {
        g_alpha_box = 0;
        efb_drawn(&g_now, st, g_box[0], g_box[1], g_box[2], g_box[3]);
        efb_drawn(&g_meant, st, g_box[0], g_box[1], g_box[2], g_box[3]);
        return;
    }
    if (g_marked && !memcmp(sc, last.sc, sizeof sc) && st->write_rgb <= last.w[0] && st->write_a <= last.w[1] && st->zwrite <= last.w[2]) return;
    memcpy(last.sc, sc, sizeof sc); last.w[0] = st->write_rgb; last.w[1] = st->write_a; last.w[2] = st->zwrite; g_marked = 1;
    efb_drawn(&g_now, st, sc[0], sc[1], sc[2], sc[3]);
    efb_drawn(&g_meant, st, sc[0], sc[1], sc[2], sc[3]);
}
static inline uint64_t mix64(uint64_t h, uint64_t v) { h = (h ^ v) * 0x9E3779B97F4A7C15ull; return h ^ h >> 29; }
/* the shape of a held run: its vertices, the matrices and uniforms it reads, the scissor */
static uint64_t held_shape(const Held* e)
{
    const WiiGxXf* x = &e->x;
    uint32_t w[WII_GX_XF_INPUTS * 5 + 3 + WII_PICA_TEXUNITS * 24], n = 0;
    unsigned rows = 1;                                                   /* component c of the matrix rows input is used */
    size_t bytes = 0;
    for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
        const WiiGxXfInput* in = &x->in[i];
        if (i >= WII_GX_XF_SRC0 && i <= WII_GX_XF_SRC2 && !x->u_on[i - WII_GX_XF_SRC0]) continue;
        w[n++] = (uint32_t)i << 24 | (uint32_t)in->fmt << 16 | (uint32_t)in->cnt << 8 | in->stride;
        if (in->cnt) { const size_t b = in->off + (size_t)in->stride * (e->total - 1u) + in->size; if (b > bytes) bytes = b; w[n++] = in->off; }
        if (in->cnt < 4) { memcpy(w + n, in->fixed, sizeof in->fixed); n += 4; }                    /* (matrix rows: some may be fixed) */
    }
    for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
        if (!x->u_on[u]) continue;
        rows |= 2u << u;
        w[n++] = 0x55000000u | (uint32_t)u << 16 | (uint32_t)x->u_stq[u] << 8 | (uint32_t)x->u_dual[u] << 4 | x->u_norm[u];
        memcpy(w + n, x->us[u], 16); memcpy(w + n + 4, x->uo[u], 16); memcpy(w + n + 8, x->uk[u], 8); n += 10;
        if (x->u_dual[u]) { memcpy(w + n, x->up[u], 48); n += 12; }
    }
    uint64_t h = hash_bytes((const uint8_t*)w, (size_t)n * 4);
    h = mix64(h, view_id());                                             /* view_clip */
    h = mix64(h, hash_bytes((const uint8_t*)x->pscale, offsetof(WiiGxXf, us) - offsetof(WiiGxXf, pscale)));     /* and the colour */
    h = mix64(h, hash_bytes((const uint8_t*)&e->st.sc_x0, 8));
    h = mix64(h, (uint64_t)x->idx_vtx << 32 | e->total);
    if (x->idx_vtx) h = mix64(h, hash_bytes((const uint8_t*)e->rows, sizeof e->rows));
    else for (int c = 0; c < 1 + WII_PICA_TEXUNITS; c++) {
        const unsigned r = (unsigned)x->in[WII_GX_XF_IDX].fixed[c];
        if ((rows >> c & 1) && r + 3 <= WII_GX_XF_ROWS) h = mix64(h, hash_bytes((const uint8_t*)e->rows[r], sizeof e->rows[0] * 3));
    }
    h = mix64(h, hash_bytes(e->data, bytes));
    return mix64(h, hash_bytes((const uint8_t*)e->idx, (size_t)e->nidx * 2));
}
/* ... and what it is painted with: the name of what it draws. 0: none */
static uint64_t held_hash(const Held* e, uint64_t shape)
{
    const WiiPicaState* st = &e->st;
    uint64_t h = mix64(shape, g_tev_name);
    h = mix64(h, (uint64_t)st->ntex);
    for (int u = 0; u < st->ntex && u < WII_PICA_TEXUNITS; u++) {
        const WiiPicaTexUnit* t = &st->tex[u];
        if (!t->tex || !t->tex->id) return 0;                            /* a texture whose content has no name */
        h = mix64(h, t->tex->id); h = mix64(h, (uint64_t)t->wrap_s | (uint64_t)t->wrap_t << 8 | (uint64_t)t->linear << 16 | (uint64_t)t->small << 24);
    }
    h = mix64(h, hash_bytes(&st->blend_on, (size_t)(&st->write_a + 1 - &st->blend_on)));
    return h ? h : 1;
}
static void held_draw(Held* e)
{
    if (e->drawn) return;
    e->drawn = 1;
    /* the backend takes every row not sent yet from xfm: those of today, over them those of the run; these are to be sent again after it */
    float rows[WII_GX_XF_ROWS][4];
    memcpy(rows, G.xfm, sizeof rows);
    for (unsigned r = 0; r < WII_GX_XF_ROWS; r++) if (e->reads[r >> 5] >> (r & 31) & 1) memcpy(rows[r], e->rows[r], sizeof rows[r]);
    e->x.xfm = &rows[0][0];
    for (int i = 0; i < 3; i++) e->x.rows_dirty[i] = g_xf_dirty[i] | e->reads[i];
    G.be.xf_draw(G.be.user, &e->st, &e->x, e->data, e->total, e->idx, e->nidx);
    memcpy(g_xf_dirty, e->reads, sizeof g_xf_dirty);
    efb_drawn(&g_now, &e->st, e->x0, e->y0, e->x1, e->y1);
    G.stats.held_drawn++;
}
static int held_in(const Held* e, int x, int y, int w, int h) { return e->x0 < x + w && e->x1 > x && e->y0 < y + h && e->y1 > y; }
static void held_draw_all(void) { for (int i = 0; i < g_nheld; i++) held_draw(g_held[i]); }
static void held_forget(void)                    /* none is known any more: their pixels are ground without a name */
{
    held_draw_all();
    for (int i = 0; i < g_nheld; i++) efb_drawn(&g_meant, &g_held[i]->st, g_held[i]->x0, g_held[i]->y0, g_held[i]->x1, g_held[i]->y1);
    g_nheld = 0;
}
/* a run in state G.st goes to the backend now. Where it can touch held ones they come first, and it is known as one without a name */
static void held_over(int x0, int y0, int x1, int y1)
{
    int any = 0;
    for (int i = 0; i < g_nheld && !any; i++) any = held_in(g_held[i], x0, y0, x1 - x0, y1 - y0);
    if (!any) return;
    if (g_nheld == HELD_MOST) { held_forget(); return; }
    held_draw_all();
    Held* e = g_held[g_nheld++];
    memset(e, 0, offsetof(Held, rows));
    e->st = G.st; e->x0 = x0; e->y0 = y0; e->x1 = x1; e->y1 = y1;
    e->h = 0; e->drawn = 1; e->gone = e->rect = e->solid_rgb = e->solid_a = 0;
}
static int z_open(const WiiPicaState* st) { return !st->ztest_on || st->zfunc == PICA_ALWAYS; }
/* nothing of run i is left where run k (later) has drawn */
static int held_under(const Held* e, const Held* k)
{
    return k->solid_rgb && (k->solid_a || !e->st.write_a) && (k->st.zwrite || !e->st.zwrite) && k->x0 <= e->x0 && k->y0 <= e->y0 && k->x1 >= e->x1 && k->y1 >= e->y1;
}
/* those that reach into the rectangle, with all that lie under them and can be seen */
static void held_draw_in(int x, int y, int w, int h)
{
    static uint8_t want[HELD_MOST];
    int any = 0;
    for (int i = g_nheld - 1; i >= 0; i--) {
        const Held* e = g_held[i];
        want[i] = (uint8_t)held_in(e, x, y, w, h);
        int under = 0;
        for (int k = i + 1; k < g_nheld && !under; k++) under = want[k] && held_under(e, g_held[k]) && !e->st.zwrite;
        if (under) { want[i] = 0; g_held[i]->drawn = 1; continue; }       /* as good as drawn: later it would come on top */
        for (int k = i + 1; k < g_nheld && !want[i]; k++) want[i] = want[k] && held_in(e, g_held[k]->x0, g_held[k]->y0, g_held[k]->x1 - g_held[k]->x0, g_held[k]->y1 - g_held[k]->y0);
        any |= want[i];
    }
    if (any) for (int i = 0; i < g_nheld; i++) if (want[i]) held_draw(g_held[i]);
}
static void held_draw_with(const WiiGxTex* t)    /* the texture is about to change */
{
    for (int i = 0; i < g_nheld; i++)
        for (int u = 0; u < g_held[i]->st.ntex && u < WII_PICA_TEXUNITS; u++) if (!g_held[i]->drawn && g_held[i]->st.tex[u].tex == t) { held_draw_all(); return; }
}
static uint64_t rect_name(int x, int y, int w, int h, int* runs);
/* the frame's end: what stays in the EFB is drawn (the runs under a clear are not here any more), what other runs hide is not */
static void held_end(void)
{
    struct Left left[8]; int nl = 0;
    for (int i = 0; i < g_nheld; i++) {
        const Held* e = g_held[i];
        int under = 0, n;
        for (int k = i + 1; k < g_nheld && !under; k++) under = held_under(e, g_held[k]);
        if (under) continue;
        if (nl < 8 && e->rect && e->solid_rgb && e->solid_a) { left[nl] = (struct Left){e->x0, e->y0, e->x1, e->y1, rect_name(e->x0, e->y0, e->x1 - e->x0, e->y1 - e->y0, &n)}; nl += left[nl].name != 0; }
        if (!e->drawn) held_draw_in(e->x0, e->y0, e->x1 - e->x0, e->y1 - e->y0);
    }
    for (int i = 0; i < g_nheld; i++) efb_drawn(&g_meant, &g_held[i]->st, g_held[i]->x0, g_held[i]->y0, g_held[i]->x1, g_held[i]->y1);
    g_nheld = 0;
    for (int i = 0; i < nl; i++) { left_gone(left[i].x0, left[i].y0, left[i].x1, left[i].y1); if (g_nleft < 8) g_left[g_nleft++] = left[i]; }
}
/* before the clear that follows copy c: runs wholly under it are gone. If one leaves something there (its alpha, its depth, what lies outside)
 * all are drawn now and none is known any more: which came first could not be told later. */
static void held_cleared(const WiiGxCopy* c)
{
    int n = 0, parts = 0;
    for (int i = 0; i < g_nheld; i++) {
        const Held* q = g_held[i];
        const WiiPicaState* st = &q->st;
        const int hit = held_in(q, c->x, c->y, c->w, c->h) && ((c->clear_rgb && st->write_rgb) || (c->clear_a && st->write_a) || (c->clear_z && st->zwrite));
        g_held[i]->gone = (uint8_t)(hit && q->x0 >= c->x && q->y0 >= c->y && q->x1 <= c->x + c->w && q->y1 <= c->y + c->h && (c->clear_rgb || !st->write_rgb) &&
                                   (c->clear_a || !st->write_a) && (c->clear_z || !st->zwrite));
        parts |= hit && !q->gone;
    }
    if (parts) {
        held_forget();
        return;
    }
    for (int i = 0; i < g_nheld; i++) if (!g_held[i]->gone) { Held* const q = g_held[i]; g_held[i] = g_held[n]; g_held[n++] = q; }
    g_nheld = n;
}
static int beside(void) { return G.st.sc_y0 >= G.rect_y + G.rect_h && G.rect_h > 0; }
/* the pixels a run can touch (its vertices on the CPU); 0: too many of them, or behind the camera: anywhere in the scissor */
static void run_box(const DrawSeg* seg, int ns, unsigned total, unsigned most)
{
    g_box_ok = g_box_full = 0;
    if (total > most || !g_plan.fast) return;
    G.tv = grow(G.tv, &G.tv_cap, total, sizeof *G.tv);
    if (!fast_vertices(&g_plan, seg, ns, G.tv)) return;
    float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
    for (unsigned i = 0; i < total; i++) {
        const float* p = G.tv[i].pos;
        if (!(p[3] > 1e-6f)) return;
        const float v[2] = {(float)G.rect_x + (p[0] / p[3] + 1.0f) * 0.5f * (float)G.rect_w, (float)G.rect_y + (1.0f - p[1] / p[3]) * 0.5f * (float)G.rect_h};
        for (int k = 0; k < 2; k++) { if (!(fabsf(v[k]) < 1e6f)) return; if (v[k] < lo[k]) lo[k] = v[k]; if (v[k] > hi[k]) hi[k] = v[k]; }
    }
    if (total == 4 && ns == 1 && (seg[0].prim == 0x80 || seg[0].prim == 0x88 || seg[0].prim == 0x98 || seg[0].prim == 0xA0)) {
        /* the four corners, each next to the one before it round the rectangle (a strip: 0 1 3 2) */
        static const uint8_t round[2][5] = {{0, 1, 2, 3, 0}, {0, 1, 3, 2, 0}};
        const uint8_t* o = round[seg[0].prim == 0x98];
        int c[4], ok = 1;
        for (int i = 0; i < 4; i++) {
            const float* p = G.tv[i].pos;
            const float x = (float)G.rect_x + (p[0] + 1.0f) * 0.5f * (float)G.rect_w, y = (float)G.rect_y + (1.0f - p[1]) * 0.5f * (float)G.rect_h;
            const int l = fabsf(x - lo[0]) < 0.01f, t = fabsf(y - lo[1]) < 0.01f;
            c[i] = l | t << 1;
            ok &= p[3] == 1.0f && p[2] <= 0 && p[2] >= -1.0f && (l || fabsf(x - hi[0]) < 0.01f) && (t || fabsf(y - hi[1]) < 0.01f);     /* and not cut off by its depth */
        }
        for (int i = 0; i < 4; i++) { const int d = c[o[i]] ^ c[o[i + 1]]; ok &= d == 1 || d == 2; }
        ok &= (c[o[0]] ^ c[o[2]]) == 3 && (c[o[1]] ^ c[o[3]]) == 3;
        if (ok && G.st.cull) {                   /* c: bit 0 left, bit 1 top. Clockwise: left top -> right top, right top -> right bottom, .. */
            const int cw = (c[o[0]] == 3 && c[o[1]] == 2) || (c[o[0]] == 2 && c[o[1]] == 0) || (c[o[0]] == 0 && c[o[1]] == 1) || (c[o[0]] == 1 && c[o[1]] == 3);
            ok = G.st.cull == (cw ? WII_PICA_CULL_CCW : WII_PICA_CULL_CW);
        }
        g_box_full = ok;
    }
    /* outward to whole pixels of an EFB of half the size (gx_citro.c); an edge exactly between two stays there */
    g_box[0] = 2 * (int)floorf(lo[0] * 0.5f + 0.02f); g_box[1] = 2 * (int)floorf(lo[1] * 0.5f + 0.02f);
    g_box[2] = 2 * (int)ceilf(hi[0] * 0.5f - 0.02f); g_box[3] = 2 * (int)ceilf(hi[1] * 0.5f - 0.02f);
    if (g_box[0] < G.st.sc_x0) g_box[0] = G.st.sc_x0;
    if (g_box[1] < G.st.sc_y0) g_box[1] = G.st.sc_y0;
    if (g_box[2] > G.st.sc_x1) g_box[2] = G.st.sc_x1;
    if (g_box[3] > G.st.sc_y1) g_box[3] = G.st.sc_y1;
    g_box_ok = g_box[0] < g_box[2] && g_box[1] < g_box[3];
    g_box_full &= g_box_ok && (float)g_box[0] > lo[0] - 0.05f && (float)g_box[1] > lo[1] - 0.05f && (float)g_box[2] < hi[0] + 0.05f && (float)g_box[3] < hi[1] + 0.05f;
}
/* the box of a run beside the picture: the same dozens of shapes in every frame. g_side: its commands (run) */
static struct { const DrawSeg* seg; int ns; unsigned total; } g_side;
static void side_box(uint64_t shape)
{
    uint64_t key = mix64(shape, (uint64_t)(uint32_t)G.rect_x << 32 | (uint32_t)G.rect_y);
    key = mix64(key, (uint64_t)(uint32_t)G.rect_w << 32 | (uint32_t)G.rect_h);
    key = mix64(key, G.st.cull) | 1u;
    struct SideBox* b = &g_sidebox[(key >> 32 ^ key >> 1) % SIDE_BOXES];
    if (b->key != key) {
        run_box(g_side.seg, g_side.ns, g_side.total, HELD_VERTS);
        b->key = key; b->ok = (uint8_t)g_box_ok; b->full = (uint8_t)g_box_full; memcpy(b->box, g_box, sizeof b->box);
    } else { g_box_ok = b->ok; g_box_full = b->full; memcpy(g_box, b->box, sizeof g_box); }
}
/* xf_send: 1 = held back */
static int held_add(const WiiGxXf* x, const uint8_t* data, unsigned total, const uint16_t* idx, unsigned nidx)
{
    if (!g_side.seg || !wii_gx_opt_skip || !beside()) return 0;
    if (!g_held_mem) {
        if (!(g_held_mem = malloc(HELD_MOST * sizeof *g_held_mem))) return 0;
        for (int i = 0; i < HELD_MOST; i++) g_held[i] = &g_held_mem[i];
    }
    if (g_nheld < HELD_MOST && g_side.total <= HELD_VERTS) {
        Held* e = g_held[g_nheld];
        e->st = G.st; e->x = *x; e->data = data; e->idx = idx; e->total = total; e->nidx = nidx;
        memset(e->reads, 0, sizeof e->reads);
        if (x->idx_vtx) { memcpy(e->rows, G.xfm, sizeof e->rows); e->reads[0] = e->reads[1] = ~0u; e->reads[2] = 3u; }
        else for (int c = 0; c < 1 + WII_PICA_TEXUNITS; c++) {
            const unsigned r = (unsigned)x->in[WII_GX_XF_IDX].fixed[c];
            if ((c && !x->u_on[c - 1]) || r + 3 > WII_GX_XF_ROWS) continue;
            memcpy(e->rows[r], &G.xfm[r * 4], sizeof e->rows[0] * 3);
            for (unsigned k = r; k < r + 3; k++) e->reads[k >> 5] |= 1u << (k & 31);
        }
        const uint64_t shape = held_shape(e);
        side_box(shape);
        if (!g_box_ok) return 0;
        g_box_ok = 0;
        e->x0 = g_box[0]; e->y0 = g_box[1]; e->x1 = g_box[2]; e->y1 = g_box[3];
        const WiiPicaState* st = &e->st;
        const int fills = g_box_full && z_open(st) && (!st->blend_on || (st->blend_eq == PICA_BLEND_ADD && st->blend_src == PICA_BF_ONE && st->blend_dst == PICA_BF_ZERO)) &&
                          (!st->atest_on || st->atest_func == PICA_ALWAYS);
        e->rect = (uint8_t)g_box_full; e->solid_rgb = fills && st->write_rgb; e->solid_a = fills && st->write_a;
        e->drawn = e->gone = 0;
        if ((e->h = held_hash(e, shape)) != 0) { g_nheld++; G.stats.held_draws++; return 1; }
        g_alpha_box = 1;
    }
    return 0;                                    /* efb_drawn_here: in order */
}
/* the content of the rectangle as a name: the ground under the runs as far as it can be seen, the runs. 0: it has none */
static uint64_t rect_name(int x, int y, int w, int h, int* runs)
{
    int from = 0, n = 0, need_z = 0, no_rgb = 0, no_a = 0;
    for (int i = g_nheld - 1; i >= 0; i--) {     /* the last run that fills it: what was there before it does not matter */
        const Held* q = g_held[i];
        if (!q->solid_rgb || q->x0 > x || q->y0 > y || q->x1 < x + w || q->y1 < y + h) continue;
        int stays = 0;
        for (int k = 0; k < i && !stays; k++) stays = held_in(g_held[k], x, y, w, h) && ((g_held[k]->st.write_a && !q->solid_a) || (g_held[k]->st.zwrite && !q->st.zwrite));
        if (!stays) { from = i; no_rgb = 1; no_a = q->solid_a; }
        break;
    }
    uint64_t h64 = 1;
    for (int i = from; i < g_nheld; i++) {
        const Held* q = g_held[i];
        if (!held_in(q, x, y, w, h)) continue;
        if (!q->h) { *runs = 1; return 0; }      /* held_over */
        n++; h64 = mix64(h64, q->h); need_z |= !z_open(&q->st);
    }
    *runs = n;
    uint32_t rgb = 0, a = 0, z = 0;
    const struct Left* left = NULL;
    for (int i = 0; i < g_nleft; i++) if (g_left[i].x0 == x && g_left[i].y0 == y && g_left[i].x1 == x + w && g_left[i].y1 == y + h) left = &g_left[i];
    if (!no_rgb && !efb_map_holds(&g_meant, EFB_RGB, x, y, w, h, &rgb)) { if (!left) return 0; h64 = mix64(h64, left->name); }
    if (!no_a && !efb_map_holds(&g_meant, EFB_A, x, y, w, h, &a)) { if (!left) return 0; h64 = mix64(h64, left->name + 1u); }
    if (need_z && !efb_map_holds(&g_meant, EFB_Z, x, y, w, h, &z)) return 0;
    h64 = mix64(h64, (uint64_t)rgb << 32 | a); h64 = mix64(h64, z);
    h64 = mix64(h64, (uint64_t)(uint32_t)x << 48 | (uint64_t)(uint32_t)y << 32 | (uint64_t)(uint32_t)w << 16 | (uint32_t)h);
    return h64 ? h64 : 1;
}
static void efb_cleared(EfbMap* m, const WiiGxCopy* c)
{
    if (m == &g_meant && g_nleft && (c->clear_rgb || c->clear_a)) left_gone(c->x, c->y, c->x + c->w, c->y + c->h);
    if (c->clear_rgb) efb_map_cleared(m, EFB_RGB, c->x, c->y, c->w, c->h, (uint32_t)c->clear_rgba[0] << 16 | (uint32_t)c->clear_rgba[1] << 8 | c->clear_rgba[2]);
    if (c->clear_a) efb_map_cleared(m, EFB_A, c->x, c->y, c->w, c->h, c->clear_rgba[3]);
    if (c->clear_z) efb_map_cleared(m, EFB_Z, c->x, c->y, c->w, c->h, c->clear_zval);
}
/* A copy of the alpha alone whose alpha is 0 but for a part (the map: the shape of Mario behind something, usually nothing): if the texture was
 * filled the same way, only this part and the last one change. */
static unsigned efb_row(unsigned iw) { return iw > 512 && iw <= wii_gx_efb_row ? wii_gx_efb_row : pot(iw); }
static void copy_part(WiiGxCopy* c, struct EfbTex* e)
{
    int r[4] = {c->x, c->y, c->x, c->y};
    const int whole[4] = {c->x, c->y, c->w, c->h};
    const int had = e->tex.part && e->tex.handle && !e->tex.lost && !memcmp(e->part_of, whole, sizeof whole) && e->tex.w == efb_row((unsigned)c->w);    /* (else it gets a new one, empty) */
    const int old[4] = {c->x + e->tex.part_x0, c->y + e->tex.part_y0, c->x + e->tex.part_x1, c->y + e->tex.part_y1};
    e->tex.part = 0;
    if (c->fmt != 7 || c->half || c->x < 0 || c->y < 0 || c->x + c->w > EFB_MAP_W || c->y + c->h > EFB_MAP_H) return;
    if (efb_map_rest(&g_now, EFB_A, c->x, c->y, c->w, c->h, 0, r) && (int64_t)(r[2] - r[0]) * (r[3] - r[1]) * 2 > (int64_t)c->w * c->h) return;
    e->now_part = 1;                             /* set in the texture once it has storage (efb_tex may make it new) */
    e->part[0] = (int16_t)(r[0] - c->x); e->part[1] = (int16_t)(r[1] - c->y); e->part[2] = (int16_t)(r[2] - c->x); e->part[3] = (int16_t)(r[3] - c->y);
    memcpy(e->part_of, whole, sizeof whole);
    if (!had) return;                            /* the first one: all of it */
    if (old[2] > old[0]) {
        if (r[2] <= r[0]) memcpy(r, old, sizeof r);
        else { r[0] = r[0] < old[0] ? r[0] : old[0]; r[1] = r[1] < old[1] ? r[1] : old[1]; r[2] = r[2] > old[2] ? r[2] : old[2]; r[3] = r[3] > old[3] ? r[3] : old[3]; }
    }
    c->px = r[0]; c->py = r[1]; c->pw = r[2] - r[0]; c->ph = r[3] - r[1];
    G.stats.copies_part++;
}
/* A copy of a drawn frame (e: its texture's entry, NULL: to the XFB). Sets c->is_clear; returns 1 if the copy itself is not needed. */
static int copy_skip(WiiGxCopy* c, struct EfbTex* e, unsigned fmt)
{
    int same = 0;
    if (!wii_gx_opt_skip) return 0;
    if (!e) {
        held_draw_in(c->x, c->y, c->w, c->h);
        held_end();
    } else {
        int runs = 0;
        uint32_t rgb = 0, a = 0;
        uint64_t name = rect_name(c->x, c->y, c->w, c->h, &runs);
        if (name) name = mix64(name, (uint64_t)c->fmt << 1 | (uint64_t)(c->half != 0)) | 1u;
        const int has_a = !runs && efb_map_holds(&g_meant, EFB_A, c->x, c->y, c->w, c->h, &a);
        const int has_rgb = !runs && efb_map_holds(&g_meant, EFB_RGB, c->x, c->y, c->w, c->h, &rgb);
        if (has_a && (has_rgb || fmt == 7)) {    /* one colour; format 7 copies the alpha alone, a texture reads it as r = g = b = a */
            if (fmt == 7) rgb = a * 0x010101u;
            const uint8_t col[4] = {(uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb, (uint8_t)a};
            e->is_flat = 1; memcpy(e->flat, col, 4);          /* (BP 0x52 has set state_dirty) */
            G.stats.copies_flat++;
            same = 1;
        } else {
            e->is_flat = 0;
            const int ask = e->tex.want_px && !e->tex.data && e->tex.px_late;     /* the backend gives texels back with a copy: once more */
            if (e->tile) name = 0;       /* its texels are to be kept: made for sure */
            if (runs && name && name == e->content && e->tex.handle && !e->tex.lost && !ask) { same = 1; G.stats.copies_same++; }
            else {
                held_draw_in(c->x, c->y, c->w, c->h);
                held_draw_with(&e->tex);
                e->content = runs ? name : 0;
                copy_part(c, e);
            }
        }
    }
    /* the clear */
    if (g_nheld && (c->clear_rgb || c->clear_a || c->clear_z)) held_cleared(c);
    {
        const uint32_t v[EFB_KINDS] = {(uint32_t)c->clear_rgba[0] << 16 | (uint32_t)c->clear_rgba[1] << 8 | c->clear_rgba[2], c->clear_rgba[3], c->clear_zval};
        const int on[EFB_KINDS] = {c->clear_rgb, c->clear_a, c->clear_z};
        int r[4], all[4], n = 0;
        for (int k = 0; k < EFB_KINDS; k++) {
            if (!on[k]) continue;
            if (c->x < 0 || c->y < 0 || c->x + c->w > EFB_MAP_W || c->y + c->h > EFB_MAP_H) { r[0] = c->x; r[1] = c->y; r[2] = c->x + c->w; r[3] = c->y + c->h; }
            else if (!efb_map_rest(&g_now, k, c->x, c->y, c->w, c->h, v[k], r)) continue;
            if (!n++) memcpy(all, r, sizeof all);
            else { all[0] = all[0] < r[0] ? all[0] : r[0]; all[1] = all[1] < r[1] ? all[1] : r[1]; all[2] = all[2] > r[2] ? all[2] : r[2]; all[3] = all[3] > r[3] ? all[3] : r[3]; }
        }
        if (n) { c->cx = all[0]; c->cy = all[1]; c->cw = all[2] - all[0]; c->ch = all[3] - all[1]; }
        else { c->is_clear = 1; if (on[0] | on[1] | on[2]) G.stats.clears_saved++; }
        efb_cleared(&g_now, c); efb_cleared(&g_meant, c); g_marked = 0;
    }
    return same;
}
/* the copy of a left-out frame: a backend may clear all the same */
static void copy_left_out(const WiiGxCopy* c)
{
    const uint32_t v[EFB_KINDS] = {(uint32_t)c->clear_rgba[0] << 16 | (uint32_t)c->clear_rgba[1] << 8 | c->clear_rgba[2], c->clear_rgba[3], c->clear_zval};
    const int on[EFB_KINDS] = {c->clear_rgb, c->clear_a, c->clear_z};
    for (int k = 0; k < EFB_KINDS; k++) {
        uint32_t was = 0;                        /* the values of the cells it touches: known and the same everywhere, or forgotten */
        if (on[k] && !(efb_map_holds(&g_now, k, c->x, c->y, c->w, c->h, &was) && was == v[k])) efb_map_drawn(&g_now, k, c->x, c->y, c->w, c->h);
        if (on[k] && !(efb_map_holds(&g_meant, k, c->x, c->y, c->w, c->h, &was) && was == v[k])) efb_map_drawn(&g_meant, k, c->x, c->y, c->w, c->h);
    }
}
/* a frame begins that is drawn: what the backends did to the EFB since the last one (gx_citro.c clears all of it after a left-out frame) */
static void skip_frame(void)
{
    g_nheld = 0; g_marked = 0;
    if (!g_clr.left_out) return;
    g_clr.left_out = 0;
    const uint32_t v[EFB_KINDS] = {g_clr.rgb, g_clr.a, g_clr.z};
    for (int k = 0; k < EFB_KINDS; k++)
        for (int s = 0; s < 2; s++) {
            if (g_now.val[k][s] != v[k]) efb_map_forget(&g_now, k, s);
            if (g_meant.val[k][s] != v[k]) efb_map_forget(&g_meant, k, s);
        }
}

int wii_gx_tc_inside(const WiiGxXf* x, int u, const float box[4], unsigned axes, const float tol[2])
{
    const unsigned row = (unsigned)x->in[WII_GX_XF_IDX].fixed[1 + u];
    if (!x->u_on[u] || x->u_norm[u] || (x->idx_vtx >> (1 + u) & 1) || row + 3 > WII_GX_XF_ROWS) return 0;
    /* the coordinate as a sum over the stored values: rows s, t, q of the matrix with scale and offset of the source in them */
    float m[3][3];
    for (int i = 0; i < (x->u_stq[u] ? 3 : 2); i++) {
        const float *M = x->xfm + 4 * (row + (unsigned)i), *s = x->us[u], *o = x->uo[u];
        m[i][0] = M[0] * s[0]; m[i][1] = M[1] * s[1]; m[i][2] = M[0] * o[0] + M[1] * o[1] + M[2] * o[2] + M[3] * o[3];
    }
    if (!x->u_stq[u]) { m[2][0] = m[2][1] = 0.0f; m[2][2] = 1.0f; }
    if (x->u_dual[u]) {
        float d[3][3];
        for (int i = 0; i < 3; i++) {
            const float* p = x->up[u][i];
            for (int k = 0; k < 3; k++) d[i][k] = p[0] * m[0][k] + p[1] * m[1][k] + p[2] * m[2][k];
            d[i][2] += p[3];
        }
        memcpy(m, d, sizeof m);
    }
    if (m[2][0] != 0.0f || m[2][1] != 0.0f || !(m[2][2] > 1e-6f)) return 0;
    for (int a = 0; a < 2; a++) {
        if (!(axes >> a & 1)) continue;
        const float k = x->uk[u][a] / m[2][2], c0 = m[a][0] * k, c1 = m[a][1] * k, c = m[a][2] * k;
        const float lo = c + (c0 > 0 ? c0 * box[0] : c0 * box[2]) + (c1 > 0 ? c1 * box[1] : c1 * box[3]);
        const float hi = c + (c0 > 0 ? c0 * box[2] : c0 * box[0]) + (c1 > 0 ? c1 * box[3] : c1 * box[1]);
        if (!(lo >= -tol[a] && hi <= 1.0f + tol[a])) return 0;
    }
    return 1;
}
/* the texture coordinates just gathered, as stored: min s, t, max s, t. More than two components (a position): no unit's */
static void tc_boxes(const WiiGxXf* x, const uint8_t* data, unsigned n, float box[WII_PICA_TEXUNITS][4])
{
    for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
        const WiiGxXfInput* in = &x->in[WII_GX_XF_SRC0 + u];
        float b[6];
        box[u][0] = box[u][1] = -1e30f; box[u][2] = box[u][3] = 1e30f;
        if (!x->u_on[u] || !in->cnt || in->cnt > 2) continue;
        xf_box(in, data, n, b);
        box[u][0] = b[0]; box[u][1] = b[1]; box[u][2] = b[3]; box[u][3] = b[4];
    }
}
static const float (*g_tbox)[4];                 /* tc_boxes of the run about to be sent, NULL: not known */
/* the units of this run that show a texture with seams once: clamped, with its smaller levels */
static int seams_unseen(const WiiGxXf* x)
{
    int n = 0;
    for (int u = 0; u < G.st.ntex; u++) {
        WiiPicaTexUnit* t = &G.st.tex[u];
        const unsigned bad = G.unit_seam[u];
        if (!bad) continue;
        const float tol[2] = {0.5f / (float)t->tex->w, 0.5f / (float)t->tex->h};
        if (!wii_gx_tc_inside(x, u, g_tbox[u], bad, tol)) continue;
        if (bad & 1) t->wrap_s = PICA_WRAP_CLAMP;
        if (bad & 2) t->wrap_t = PICA_WRAP_CLAMP;
        t->small = 1; n++;
        ((WiiGxTex*)(uintptr_t)t->tex)->want_small = 1;
    }
    G.stats.runs_unseamed += n != 0;
    return n;
}
static void xf_send(FastPlan* P, const uint8_t* data, unsigned total, const uint16_t* idx, unsigned nidx)
{
    WiiGxXf* x = &P->xf;
    for (int u = 0; u < WII_PICA_TEXUNITS; u++)
        if (x->u_on[u] && x->u_dual[u]) memcpy(x->up[u], &G.xfm[0x500 + P->xf_post[u] * 4], sizeof x->up[u]);
    WiiPicaTexUnit was[WII_PICA_TEXUNITS];
    int other = 0;
    if (G.seams && g_tbox) { memcpy(was, G.st.tex, sizeof was); other = seams_unseen(x); }
    g_tbox = NULL;
    if (!held_add(x, data, total, idx, nidx)) {
        efb_drawn_here();
        memcpy(x->rows_dirty, g_xf_dirty, sizeof x->rows_dirty);         /* a held run drawn just now has set them all */
        G.be.xf_draw(G.be.user, &G.st, x, data, total, idx, nidx);
        memset(g_xf_dirty, 0, sizeof g_xf_dirty);
    }
    if (other) memcpy(G.st.tex, was, sizeof was);        /* the next run may show it again and again */
    G.stats.tris += nidx / 3;
    G.stats.verts += total; G.stats.vtx_xf += total;
    G.stats.xf_draws++;
}

/* the RAM the run of entry e reads: its list and, per indexed array, the span of the indices used. 0: cannot be kept */
static int vc_ranges(VcEnt* e, const FastPlan* P, const DrawSeg* seg, int ns, unsigned size)
{
    e->nr = 0;
    if (!vc_range(e, e->ga, e->len)) return 0;
    for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
        const int k = P->xf_item[i];
        if (!P->xf.in[i].cnt || P->xf_share[i] >= 0 || i == WII_GX_XF_IDX || k < 0 || !P->it[k].mode) continue;
        const FastItem* it = &P->it[k];
        unsigned lo = ~0u, hi = 0;
        for (int s = 0; s < ns; s++) {
            const uint8_t* q = seg[s].p + it->off;
            for (unsigned c = 0; c < seg[s].count; c++, q += size) { const unsigned v = it->mode == 1 ? q[0] : be16(q); if (v > hi) hi = v; if (v < lo) lo = v; }
        }
        if (lo > hi || !vc_range(e, it->addr + lo * it->stride, (hi - lo) * it->stride + it->nb)) return 0;
    }
    return 1;
}

/* The run's parts (wii_xf_chunk.h) lie behind its indices */
static uint32_t chunk_at(uint32_t bytes, uint32_t nidx) { return (bytes + nidx * 2 + 3u) & ~3u; }
static uint32_t chunk_room(uint32_t nidx) { return wii_gx_opt_chunks ? wii_xf_chunk_count(nidx) * (uint32_t)sizeof(WiiXfChunk) + 4u : 0u; }

/* Equal vertices of a run: every index names the first of them. The game's lists are thousands of short strips and fans that repeat their
 * neighbours' vertices; the PICA keeps the last vertices it has computed by their index. The triangles stay as they are. */
static void unify(const FastPlan* P, const uint8_t* data, unsigned total, uint16_t* idx, unsigned nidx)
{
    static uint16_t* tab; static size_t tab_cap;             /* the hash table (first vertex + 1) and behind it each vertex's first equal one */
    unsigned size = 64;
    while (size < 2 * total) size *= 2;
    if (total > 0xFFFE) return;
    tab = grow(tab, &tab_cap, size + total, sizeof *tab);
    if (!tab) return;
    memset(tab, 0, size * sizeof *tab);
    uint16_t* const first = tab + size;
    struct { const uint32_t* p; unsigned words, step; } a[WII_GX_XF_INPUTS];
    int na = 0;
    for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
        const WiiGxXfInput* in = &P->xf.in[i];
        if (in->cnt && P->xf_share[i] < 0) { a[na].p = (const uint32_t*)(const void*)(data + in->off); a[na].step = in->stride / 4u; a[na++].words = in->size / 4u; }
        if (na == 1 && a[0].step != a[0].words) { a[0].p = (const uint32_t*)(const void*)data; a[0].words = a[0].step; break; }      /* together: the whole vertex */
    }
    for (unsigned v = 0; v < total; v++) {
        uint32_t h = 0;
        for (int i = 0; i < na; i++) { const uint32_t* w = a[i].p + v * a[i].step; for (unsigned k = 0; k < a[i].words; k++) h = (h ^ w[k]) * 0x9E3779B1u ^ h >> 15; }
        unsigned s = (h ^ h >> 16) & (size - 1);
        for (;; s = (s + 1) & (size - 1)) {
            if (!tab[s]) { tab[s] = (uint16_t)(v + 1); first[v] = (uint16_t)v; break; }
            const unsigned o = tab[s] - 1u;
            int same = 1;
            for (int i = 0; i < na && same; i++) for (unsigned k = 0; k < a[i].words && same; k++) same = a[i].p[v * a[i].step + k] == a[i].p[o * a[i].step + k];
            if (same) { first[v] = (uint16_t)o; break; }
        }
    }
    for (unsigned i = 0; i < nidx; i++) idx[i] = first[idx[i]];
}

/* Nobody sees in which order the triangles of a run are drawn: nothing is blended, the depth test keeps the nearest. (Two at the very same
 * depth: the last one shows; a run whose triangles lie on each other like this is not known in the game.) */
static int order_free(void)
{
    const WiiPicaState* st = &G.st;
    return wii_gx_opt_order && !st->blend_on && st->ztest_on && st->zwrite && (st->zfunc == PICA_LESS || st->zfunc == PICA_LEQUAL || st->zfunc == PICA_GREATER || st->zfunc == PICA_GEQUAL);
}
/* After unify: the unused vertices go, the others and the triangles get an order the GPU reads well (wii_xf_order.h). The run's new number
 * of indices; *total: of its vertices. *was: the old number of each vertex (valid until the next call), NULL: as before */
static unsigned tidy(const FastPlan* P, uint8_t* data, unsigned* total, uint16_t* idx, unsigned nidx, const uint16_t** was)
{
    static uint16_t* tab; static size_t tab_cap;
    static uint8_t* copy; static size_t copy_cap;
    static WiiXfOrder* ord;
    const unsigned nv = *total;
    unsigned rec = 0;
    *was = NULL;
    for (int i = 0; i < WII_GX_XF_INPUTS; i++) if (P->xf.in[i].cnt) rec = P->xf.in[i].stride;
    if (!wii_gx_opt_order || !wii_gx_opt_together || nv > 0xFFFE || !rec) return nidx;
    tab = grow(tab, &tab_cap, (size_t)nv * 2, sizeof *tab);
    copy = grow(copy, &copy_cap, (size_t)nv * rec, 1);
    if (!tab || !copy) return nidx;
    const unsigned solid = wii_xf_solid(idx, nidx);
    if (!solid) return nidx;                     /* (nothing to be seen: the first indices are as they were) */
    if (order_free()) {
        if (!ord) ord = malloc(sizeof *ord);
        if (ord) wii_xf_fans(idx, solid, nv, ord);
    }
    uint16_t* const perm = tab, *const map = tab + nv;
    const unsigned used = wii_xf_renumber(idx, solid, nv, perm, map);
    memcpy(copy, data, (size_t)nv * rec);
    for (unsigned v = 0; v < used; v++) memcpy(data + (size_t)v * rec, copy + (size_t)perm[v] * rec, rec);
    *total = used; *was = perm;
    return solid;
}

/* the parts of the pool handed out to be written since the backend asked last (wii_gx_vc_written) */
#define VC_NEW 8
static struct { uint32_t lo, hi; } g_vc_new[VC_NEW];
static unsigned g_vc_nnew;
static void vc_note(uint32_t lo, uint32_t hi)
{
    for (unsigned i = 0; i < g_vc_nnew; i++)     /* the next entry follows the last one: one range */
        if (lo <= g_vc_new[i].hi && hi >= g_vc_new[i].lo) { if (lo < g_vc_new[i].lo) g_vc_new[i].lo = lo; if (hi > g_vc_new[i].hi) g_vc_new[i].hi = hi; return; }
    if (g_vc_nnew < VC_NEW) { g_vc_new[g_vc_nnew].lo = lo; g_vc_new[g_vc_nnew++].hi = hi; return; }
    unsigned b = 0; uint32_t bd = ~0u;           /* full: the nearest one grows */
    for (unsigned i = 0; i < VC_NEW; i++) { const uint32_t d = lo > g_vc_new[i].hi ? lo - g_vc_new[i].hi : g_vc_new[i].lo - hi; if (d < bd) { bd = d; b = i; } }
    if (lo < g_vc_new[b].lo) g_vc_new[b].lo = lo;
    if (hi > g_vc_new[b].hi) g_vc_new[b].hi = hi;
}
unsigned wii_gx_vc_written(uint32_t r[][2], unsigned max)
{
    const unsigned n = g_vc_nnew;
    if (n > max) return 0;                       /* nothing is forgotten */
    for (unsigned i = 0; i < n; i++) { r[i][0] = g_vc_new[i].lo; r[i][1] = g_vc_new[i].hi - g_vc_new[i].lo; }
    g_vc_nnew = 0;
    return n;
}

/* Where entry e's data goes: its own memory if it is large enough and neither this frame nor the last one has drawn from it (the GPU
 * has finished the frames before), else new pool memory. NULL: no room */
static uint8_t* vc_room(VcEnt* e, uint32_t need)
{
    if (e->data && e->cap >= need && !in_use(e->used)) { vc_note((uint32_t)(e->data - g_vc.pool), (uint32_t)(e->data - g_vc.pool) + need); return e->data; }
    need = (need + 15u) & ~15u;
    if (g_vc.cap - g_vc.used < need) { g_vc.want_reset = 1; G.stats.vc_full++; return NULL; }
    e->data = g_vc.pool + g_vc.used; e->cap = need;
    vc_note((uint32_t)g_vc.used, (uint32_t)g_vc.used + need);
    g_vc.used += need;
    G.stats.vc_pool_used = g_vc.used;
    return e->data;
}
/* entry e needs only so much of what vc_room just gave it */
static void vc_shrink(VcEnt* e, uint32_t need)
{
    need = (need + 15u) & ~15u;
    if (need >= e->cap || e->data + e->cap != g_vc.pool + g_vc.used) return;       /* not the last one: it keeps the room */
    g_vc.used -= e->cap - need; e->cap = need;
    G.stats.vc_pool_used = g_vc.used;
}

/* The run through the GPU transform. 0: not taken (the CPU path draws it); 1: done (drawn or dropped). */
static int xf_run(const Reader* rd, const DrawSeg* seg, int ns, unsigned total, uint64_t* tp)
{
    FastPlan* P = &g_plan;
    const unsigned size = (unsigned)rd->size;
    VcEnt* e = g_vc.fill;                        /* the vertex cache's entry for this run (NULL: none) */
    g_vc.fill = NULL;
    const uint8_t* base[20];
    for (int i = 0; i < P->nitems; i++) {        /* as fast_vertices: indexed arrays wholly in RAM */
        const FastItem* it = &P->it[i];
        base[i] = it->base;
        if (it->mode && !it->span_ok) {
            unsigned mx = 0;
            for (int s = 0; s < ns; s++) {
                const uint8_t* q = seg[s].p + it->off;
                for (unsigned k = 0; k < seg[s].count; k++, q += size) { const unsigned v = it->mode == 1 ? q[0] : be16(q); if (v > mx) mx = v; }
            }
            if (!(base[i] = fast_span(it->addr, it->stride, it->nb, mx))) return 0;
        }
    }
    unsigned ntri = 0;
    for (int i = 0; i < ns; i++) ntri += seg_tris(seg[i].prim, seg[i].count);
    WiiGxXf* x = &P->xf;
    const unsigned bytes = xf_offsets(P, total);
    if (!ntri) { G.stats.verts += total; return 1; }
    /* vertex cache: first sight (or a changed list): remember it; unchanged since: convert into the pool; an entry whose
       comparison is due (it is READY and vc_draw did not draw it): convert as usual, then compare */
    const int compare = e && e->state == VC_READY;
    int keep = 0;
    uint32_t gen = 0;
    if (e && e->state == VC_SEEN) {
        VcEnt probe = *e;
        probe.ga = e->ga; probe.len = g_vc.fill_len; probe.nr = 0;
        if (!vc_range(&probe, probe.ga, probe.len)) e->state = VC_NEVER;
        else {
            gen = vc_gen(&probe);
            if (e->len == probe.len && e->gen == gen && e->nr) {
                if (e->hold) e->hold--;
                else {
                    if (!vc_ranges(&probe, P, seg, ns, size)) e->state = VC_NEVER;
                    else { gen = vc_gen(&probe); keep = 1; e->len = probe.len; e->nr = probe.nr; memcpy(e->r, probe.r, sizeof e->r); }
                }
            } else { e->len = probe.len; e->gen = gen; e->nr = 1; e->r[0] = probe.r[0]; }
        }
    }
    uint16_t* idx = NULL;
    uint8_t* data = keep ? vc_room(e, chunk_at(bytes ? bytes : 16, ntri * 3) + chunk_room(ntri * 3)) : NULL;
    if (data) idx = (uint16_t*)(void*)(data + (bytes ? bytes : 16));
    else {
        if (keep) { keep = 0; e->gen = 0; e->nr = 0; }   /* no room: seen again as new */
        data = G.be.xf_alloc(G.be.user, bytes ? bytes : 16, ntri * 3, &idx);
    }
    if (!data || !idx) { G.stats.verts += total; G.stats.xf_dropped++; return 1; }
    x->nrm_same = 0;
    if (keep || compare) memset(data, 0, bytes);   /* the gaps between arrays and in short elements: compared too */
    for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
        const WiiGxXfInput* in = &x->in[i];
        if (!in->cnt || (P->xf_share[i] >= 0 && !wii_gx_opt_together)) continue;
        if (i == WII_GX_XF_IDX) { if (!xf_rows(P, seg, ns, size, data + in->off, in->stride, &x->nrm_same)) { if (e) e->state = VC_NEVER; return 0; } continue; }
        const int k = P->xf_item[i];
        xf_gather(&P->it[k], P->xf_conv[i], seg, ns, size, base[k], data + in->off, in->stride);
    }
    x->nrm_unit = P->xf_nrm == -1 || (P->xf_nrm >= 0 && xf_nrm_unit(&x->in[P->xf_nrm], data, total, x->us[P->xf_nrm - WII_GX_XF_SRC0][0]));
    x->has_box = (keep || wii_gx_opt_boxes) && x->in[WII_GX_XF_POS].cnt;     /* worth it only for what is drawn again and again */
    if (x->has_box) xf_box(&x->in[WII_GX_XF_POS], data, total, x->box);
    if (keep) { e->nrm_unit = x->nrm_unit; e->nrm_same = x->nrm_same; memcpy(e->box, x->box, sizeof e->box); }
    static float tbox[WII_PICA_TEXUNITS][4];
    if (keep || G.seams) { tc_boxes(x, data, total, keep ? e->tbox : tbox); g_tbox = (const float (*)[4])(keep ? e->tbox : tbox); }
    prof_mark(tp, WII_GX_PROF_VERTEX, 0);
    uint16_t* o = idx;
    for (int i = 0, b = 0; i < ns; b += (int)seg[i].count, i++) o = seg_indices(o, seg[i].prim, seg[i].count, (unsigned)b);
    x->nchunk = 0; x->chunk = NULL;
    unsigned nidx = ntri * 3, len = bytes ? bytes : 16;
    const uint16_t* was = NULL;                  /* the vertices' numbers in the stream */
    if ((keep || compare || wii_gx_opt_boxes) && wii_gx_opt_unify) {
        unify(P, data, total, idx, nidx);
        nidx = tidy(P, data, &total, idx, nidx, &was);
        if (was) {
            const unsigned l = xf_offsets(P, total);
            if (keep) {                          /* the indices follow the vertices, the rest of the room goes back */
                memmove(data + l, idx, nidx * 2u); idx = (uint16_t*)(void*)(data + l);
                vc_shrink(e, chunk_at(l, nidx) + chunk_room(nidx));
            }
            len = l;
        }
    }
    if ((keep || wii_gx_opt_boxes) && wii_gx_opt_chunks && x->has_box) {
        WiiXfChunk* const c = keep ? (WiiXfChunk*)(void*)(data + chunk_at(len, nidx)) : malloc(chunk_room(nidx));    /* (tests only: never freed) */
        if (c && wii_xf_chunks_make(c, &x->in[WII_GX_XF_POS], data, x->box, idx, nidx)) { x->chunk = c; x->nchunk = wii_xf_chunk_count(nidx); }
    }
    if (keep) {
        e->nchunk = x->nchunk;
        e->state = VC_READY; e->gen = gen; e->total = total; e->nidx = nidx; e->bytes = len; e->draws = (uint16_t)ns;
        e->used = e->checked = (uint32_t)G.stats.frames;
        if (e->fills < 255) e->fills++;
        G.stats.vc_fills++;
    } else if (compare) {
        G.stats.vc_checks++;
        e->checked = (uint32_t)G.stats.frames; g_vc.check_frame = e->checked + 1;
        if (e->total != total || e->nidx != nidx || e->bytes != len || memcmp(e->data, data, was ? len : bytes) || memcmp(e->data + e->bytes, idx, nidx * 2)) {
            /* only an unreported change counts: the RAM may have changed for good reason since vc_draw looked */
            if (vc_gen(e) == e->gen) {
                G.stats.vc_stale++;
                if (G.stats.vc_stale <= 8) fprintf(stderr, "wii_gx: vertex cache: list 0x%08X (%u bytes) or its arrays changed without a report\n", e->ga, e->len);
            }
            e->state = VC_SEEN; e->gen = 0; e->nr = 0; e->len = 0; e->hold = 8;
        }
    }
    prof_mark(tp, WII_GX_PROF_INDEX, 0);
    xf_send(P, data, total, idx, nidx);
    prof_mark(tp, WII_GX_PROF_BACKEND, 0);
    if (wii_gx_debug_xf || wii_gx_debug_draw) {  /* offline checks: the CPU path's vertices of the same run */
        unsigned all = 0;
        for (int i = 0; i < ns; i++) all += seg[i].count;
        G.tv = grow(G.tv, &G.tv_cap, all + total, sizeof *G.tv);
        if (!fast_vertices(P, seg, ns, G.tv)) return 1;
        if (was) for (unsigned v = 0; v < total; v++) G.tv[all + v] = G.tv[was[v]];
        if (wii_gx_debug_xf) wii_gx_debug_xf(x, data, total, idx, nidx, was ? G.tv + all : G.tv);
        if (wii_gx_debug_draw)
            for (int i = 0, b = 0; i < ns; b += (int)seg[i].count, i++)
                if (seg_tris(seg[i].prim, seg[i].count))
                    wii_gx_debug_draw(G.bp, G.kregs, G.xf[0x103F] & 15, &G.st, &G.map, seg[i].prim, seg[i].count, G.tv + b, seg[i].count);
    }
    return 1;
}

/* What every run needs before its vertices: the frame open, the state and the plan up to date. 0: nothing is drawn now. */
static void state_check(const Reader* rd)       /* has every register the state / plan depends on been noticed? */
{
    static WiiPicaState a; static FastPlan p, q;
    a = G.st; p = g_plan;
    const WiiGxTevMap m = G.map;
    const DrawConst dc = G_dc;
    uint32_t avg[8]; memcpy(avg, g_was.tex_avg, sizeof avg);
    g_tev_dirty = 1; g_tev_fresh = 1; update_state(); if (G.map.ndrop) drop_use(avg); g_tev_fresh = 0;
    g_dc_view = g_clip_view = 0;
    plan_build(&q, rd);
    q.gen = p.gen;
    for (FastPlan* x = &p; x; x = x == &p ? &q : NULL) {          /* set per run, not by plan_build */
        for (int i = 0; i < WII_GX_XF_INPUTS; i++) { x->xf.in[i].off = 0; x->xf.in[i].stride = x->xf.in[i].size; }
        memset(x->xf.up, 0, sizeof x->xf.up); memset(x->xf.rows_dirty, 0, sizeof x->xf.rows_dirty);
        x->xf.nrm_unit = x->xf.nrm_same = x->xf.has_box = 0; memset(x->xf.box, 0, sizeof x->xf.box); x->xf.nchunk = 0; x->xf.chunk = NULL;
    }
    G.stats.state_checks++;
    const int bad = (memcmp(&a, &G.st, sizeof a) ? 1 : 0) | (memcmp(&m, &G.map, sizeof m) ? 2 : 0) | (memcmp(&p, &q, sizeof p) ? 4 : 0) | (memcmp(&dc, &G_dc, sizeof dc) ? 8 : 0);
    if (bad && ++G.stats.state_stale <= 8) fprintf(stderr, "wii_gx: a kept state is out of date (what: %d)\n", bad);
}

static void rec_start(void)                      /* run_begin: this frame is left out */
{
    if (!wii_gx_opt_redo || g_rec.redo) return;
    if (!g_rec.at && !(g_rec.at = malloc(sizeof *g_rec.at))) return;
    memcpy(g_rec.at->cp, G.cp, sizeof G.cp); memcpy(g_rec.at->xf, G.xf, sizeof G.xf); memcpy(g_rec.at->bp, G.bp, sizeof G.bp);
    memcpy(g_rec.at->kregs, G.kregs, sizeof G.kregs); g_rec.at->bpmask = G.bpmask;
    /* the frame's commands start with the top-level one its first draw is in: a display list's writes before that draw have the same
       effect twice */
    g_rec.from = g_rec.top; g_rec.copies = 0; g_rec.on = 1;
}

/* The left-out textures of the run seg[0..ns): one that is looked up by the normals is read where DROP_SAMPLES of its vertices point */
#define DROP_SAMPLES 8u
#define DROP_MEMOS 128
static void tex_read(const WiiGxTex* t, uint32_t mode, float s, float v, float out[4])       /* linear, GX wrap modes */
{
    WiiGxTex q = *t;
    q.data = (uint8_t*)(uintptr_t)tex_px(t);
    if (!(fabsf(s) < 1e4f)) s = 0;
    if (!(fabsf(v) < 1e4f)) v = 0;
    const float fx = s * (float)t->iw - 0.5f, fy = v * (float)t->ih - 0.5f, x0 = floorf(fx), y0 = floorf(fy);
    for (int k = 0; k < 4; k++) out[k] = 0;
    for (int i = 0; i < 4; i++) {
        int c[2] = {(int)x0 + (i & 1), (int)y0 + (i >> 1)};
        const int n[2] = {(int)t->iw, (int)t->ih};
        for (int a = 0; a < 2; a++) {
            const unsigned m = mode >> (2 * a) & 3;
            if (m == 1) c[a] = (c[a] % n[a] + n[a]) % n[a];
            else if (m == 2) { c[a] = (c[a] % (2 * n[a]) + 2 * n[a]) % (2 * n[a]); if (c[a] >= n[a]) c[a] = 2 * n[a] - 1 - c[a]; }
            else c[a] = c[a] < 0 ? 0 : c[a] >= n[a] ? n[a] - 1 : c[a];
        }
        const float w = (i & 1 ? fx - x0 : 1 - (fx - x0)) * (i >> 1 ? fy - y0 : 1 - (fy - y0));
        uint8_t p[4];
        wii_gx_texel(&q, (unsigned)c[0], (unsigned)c[1], p);
        for (int k = 0; k < 4; k++) out[k] += w * p[k];
    }
}
/* the normal of one vertex as read_vertex finds it: its bytes, not its index (the game writes new normals into the same array) */
static uint64_t normal_key(const Item* it, const uint8_t* raw)
{
    const unsigned nb = 3u * (COMP_SIZE[it->fmt] ? COMP_SIZE[it->fmt] : 4u);
    uint8_t b[12] = {0};
    if (it->desc != 1) {
        wii_gx_ram_kind = WII_GX_RAM_VERTEX;
        raw = ram_ptr(G.cp[0xA1] + (it->desc == 2 ? raw[0] : (unsigned)be16(raw)) * G.cp[0xB1], nb);
        if (!raw) return 1;
    }
    memcpy(b, raw, nb);
    uint32_t w[3]; memcpy(w, b, sizeof w);
    return mix64(mix64(2u + it->fmt, (uint64_t)w[0] << 32 | w[1]), w[2]);
}
static struct DropMemo { uint64_t key; uint32_t avg[8]; } g_drop[DROP_MEMOS];      /* a camera that stands still: the same colours again */
static void drop_colours(const Reader* rd, const DrawSeg* seg, int ns)
{
    uint8_t avg[8][4];
    memcpy(avg, g_base_avg, sizeof avg);
    unsigned total = 0;
    for (int i = 0; i < ns; i++) total += seg[i].count;
    /* all that the colours are made of */
    uint64_t key = hash_bytes((const uint8_t*)avg, sizeof avg);
    int moves = 0;                               /* matrices per vertex: not kept */
    const Item* nrm = NULL;
    size_t nrm_at = 0, at = 0;
    for (int k = 0; k < rd->n; at += rd->it[k++].size) {
        moves |= rd->it[k].kind == IT_PNMTX || rd->it[k].kind == IT_TEXMTX;
        if (rd->it[k].kind == IT_NRM) { nrm = &rd->it[k]; nrm_at = at; }
    }
    for (int d = 0; d < G.map.ndrop && total && !moves; d++) {
        const unsigned tm = G.map.drop_texmap[d], tc = G.map.drop_texcoord[d];
        if (tm >= 8 || (G.xf[0x1040 + tc] >> 4 & 7) || (G.xf[0x1040 + tc] >> 7 & 31) != 1) continue;
        uint32_t m0;
        const WiiGxTex* t = texture(tm, &m0);
        const unsigned row = tc < 4 ? G.xf[0x1018] >> (6 + 6 * tc) & 63 : G.xf[0x1019] >> (6 * (tc - 4)) & 63;
        const uint32_t w[9] = {tm | tc << 8 | (uint32_t)t->avg_known << 16 | (uint32_t)(tex_px(t) != NULL) << 17, m0, (uint32_t)(uintptr_t)t, (uint32_t)t->id, (uint32_t)(t->id >> 32), t->px_gen,
                                G.xf[0x1040 + tc], G.xf[0x1050 + tc], G.xf[0x1012] & 1};
        key = mix64(key, hash_bytes((const uint8_t*)w, sizeof w));
        key = mix64(key, hash_bytes((const uint8_t*)&G.xfm[row * 4], 48));
        if (G.xf[0x1012] & 1) key = mix64(key, hash_bytes((const uint8_t*)&G.xfm[0x500 + (G.xf[0x1050 + tc] & 63) * 4], 48));
    }
    const unsigned ns8 = total < DROP_SAMPLES ? total : DROP_SAMPLES;
    for (unsigned k = 0, i = 0, before = 0; k < ns8 && !moves; k++) {
        const unsigned v = (2 * k + 1) * total / (2 * ns8);
        while (v - before >= seg[i].count) before += seg[i++].count;
        if (nrm) key = mix64(key, normal_key(nrm, seg[i].p + (size_t)(v - before) * (size_t)rd->size + nrm_at));
    }
    struct DropMemo* memo = &g_drop[(key >> 32 ^ key) % DROP_MEMOS];
    if (!moves && memo->key == key) { drop_use(memo->avg); G.stats.drop_runs++; return; }
    for (int d = 0; d < G.map.ndrop && total; d++) {
        const unsigned tm = G.map.drop_texmap[d], tc = G.map.drop_texcoord[d];
        if (tm >= 8 || (G.xf[0x1040 + tc] >> 4 & 7) || (G.xf[0x1040 + tc] >> 7 & 31) != 1) continue;     /* not by the normals: the mean */
        uint32_t m0;
        const WiiGxTex* t = texture(tm, &m0);
        if (!t->avg_known || !tex_px(t)) continue;
        const unsigned n = total < DROP_SAMPLES ? total : DROP_SAMPLES;
        float sum[4] = {0, 0, 0, 0};
        for (unsigned k = 0; k < n; k++) {
            unsigned v = (2 * k + 1) * total / (2 * n);
            int i = 0;
            while (v >= seg[i].count) v -= seg[i++].count;
            RawVtx rv; float s, q, c[4];
            read_vertex(rd, seg[i].p + (size_t)v * (size_t)rd->size, &rv);
            texgen(&rv, rv.col[0], tc, &s, &q);
            tex_read(t, m0, s, q, c);
            for (int j = 0; j < 4; j++) sum[j] += c[j];
        }
        for (int j = 0; j < 4; j++) avg[tm][j] = (uint8_t)(sum[j] / (float)n + 0.5f);
    }
    uint32_t w[8];
    memcpy(w, avg, sizeof w);
    if (!moves) { memo->key = key; memcpy(memo->avg, w, sizeof w); }
    drop_use(w);
    G.stats.drop_runs++;
}
/* the draws of one vertex format from buf on with no other command between them, as run() takes them */
static int segs_at(const Reader* rd, const uint8_t* buf, size_t n, DrawSeg* seg, size_t* used)
{
    const unsigned fmt = buf[0] & 7;
    int ns = 0; unsigned total = 0; size_t q = 0;
    const int maxseg = wii_gx_opt_runs ? RUN_SEGS : 1;
    while (ns < maxseg && q + 3 <= n && (buf[q] & 0x80) && (buf[q] & 7) == fmt) {
        const unsigned c = be16(buf + q + 1);
        const size_t need = (size_t)rd->size * c;
        if (q + 3 + need > n || (ns && total + c > RUN_VERTS)) break;
        seg[ns].p = buf + q + 3; seg[ns].count = c; seg[ns].prim = buf[q] & 0xF8u; ns++;
        total += c; q += 3 + need;
    }
    *used = q;
    return ns;
}

/* wii_gx_copy_no_room: the storage of the copy that was not used for the longest time goes back (its address stays: drawn with, it is white) */
static void copy_other_free(struct EfbTex* e)     /* the texture kept for the address's other size (efb_tex) */
{
    if (!e->other.handle) return;
    if (G.be.tex_free) G.be.tex_free(G.be.user, e->other.handle);
    G.stats.efb_tex_bytes -= (uint64_t)e->other.w * e->other.h * 4;
    memset(&e->other, 0, sizeof e->other);
}
static void copy_make_room(void)
{
    wii_gx_copy_no_room = 0;
    int old = -1, two = -1;
    for (int i = 0; i < G.n_efb; i++) {
        if (G.efb[i].tex.handle && (uint32_t)G.stats.frames - G.efb[i].used >= WII_GX_COPY_STALE && (old < 0 || (int32_t)(G.efb[i].used - G.efb[old].used) < 0)) old = i;
        if (G.efb[i].other.handle && (uint32_t)G.stats.frames - G.efb[i].other_used >= WII_GX_COPY_STALE && (two < 0 || (int32_t)(G.efb[i].other_used - G.efb[two].other_used) < 0)) two = i;
    }
    if (two >= 0) { copy_other_free(&G.efb[two]); G.stats.copies_dropped++; return; }        /* nothing can be drawn with that one */
    if (old < 0) return;
    WiiGxTex* t = &G.efb[old].tex;
    held_draw_with(t);
    if (G.be.tex_free) G.be.tex_free(G.be.user, t->handle);
    G.stats.efb_tex_bytes -= (uint64_t)t->w * t->h * 4;
    memset(t, 0, sizeof *t);
    G.efb[old].content = 0; G.efb[old].now_part = 0;
    G.stats.copies_dropped++;
    G.state_dirty = 1;
}

static uint64_t g_run_tp;                        /* the clock at the last phase boundary (0: this run is not timed) */
static int g_run_ready;                          /* run_begin was done for the run draw_run gets next */
static int run_begin(const Reader* rd)
{
    if (!G.frame_open) {
        G.frame_open = 1;
        const uint64_t t0 = wii_gx_clock ? wii_gx_clock() : 0;
        const int empty = g_vc.want_reset && (uint32_t)G.stats.frames - g_vc.last_reset > VC_RESET_MIN;      /* the pool is full */
        wii_gx_want_idle = empty; wii_gx_efb_anew = 0;
        G.drawing = G.be.frame_begin ? G.be.frame_begin(G.be.user) : 1;
        wii_gx_want_idle = 0;
        if (wii_gx_clock) G.stats.prof_raw[WII_GX_PROF_FRAME_BEGIN] += wii_gx_clock() - t0;
        if (G.drawing) {
            G.stats.frames_drawn++;
            if (wii_gx_efb_anew) g_clr.left_out = 1;
            skip_frame();
            if (wii_gx_copy_no_room) copy_make_room();
            G.drawn_prev = G.drawn_now; G.drawn_now = (uint32_t)G.stats.frames;
            /* the GPU has finished every frame (wii_gx_want_idle) and this one has drawn nothing yet: the pool can be emptied */
            if (empty) {
                vc_clear(); g_vc.last_reset = (uint32_t)G.stats.frames; G.stats.vc_resets++;
            }
        } else { rec_start(); g_clr.left_out = 1; }
    }
    if (!G.drawing || !G.be.draw) return 0;
    uint64_t tex_before = 0;
    g_run_tp = 0;
    G.stats.prof_draws++;
    if (wii_gx_clock && prof_pick()) {           /* sampled time split (per run) */
        if (g_prof_read == ~0ull) prof_calibrate();
        G.stats.prof_sampled++; tex_before = g_prof_tex_total; g_run_tp = wii_gx_clock();
    }
    if (G.state_dirty) update_state();
    prof_mark(&g_run_tp, WII_GX_PROF_STATE, g_prof_tex_total - tex_before);   /* textures are counted on their own */
    if (g_plan.gen != g_vgen || g_plan.rd != rd) plan_get(rd);
    if (wii_gx_opt_state_check) state_check(rd);
    prof_mark(&g_run_tp, WII_GX_PROF_CONST, 0);
    g_run_ready = 1;
    return 1;
}
static inline int xf_wanted(void)
{
    return g_plan.fast && g_plan.xf_ok && wii_gx_opt_xf && wii_gx_opt_fast_vtx && G.be.xf_draw && G.be.xf_alloc;
}
/* The ARM11 loads no line ahead by itself and the stream was written by another core: the line after next is asked for while this
 * one is read (39 % of the GX thread's time went into the stream on the 2DS, 4x of what its instructions take in Azahar). A hint: it
 * never faults, past the end neither. Its gain cannot be seen before it ran on the 2DS */
#define STREAM_AHEAD(p) __builtin_prefetch(p)

/* A run of a display list (first draw at p = guest RAM offset ga, n bytes left): drawn from the vertex cache; returns its
 * stream bytes. 0: not there; g_vc.fill is then the entry xf_run works on. */
static size_t vc_draw(const Reader* rd, const uint8_t* p, size_t n, uint32_t ga)
{
    (void)rd;
    if (!xf_wanted()) return 0;
    const uint32_t frame = (uint32_t)G.stats.frames;
    VcEnt* e = vc_find(ga, g_plan.sig ^ (order_free() ? 0x5A17u : 0u), frame);
    if (!e || e->state == VC_NEVER) return 0;
    g_vc.fill = e;
    if (e->state == VC_READY) {
        if (vc_gen(e) != e->gen) {               /* reported changed: convert again after it was unchanged for a while */
            G.stats.vc_changed++;
            e->state = VC_SEEN; e->gen = 0; e->nr = 0; e->len = 0;
            e->hold = (uint8_t)(e->fills < 6 ? (1u << e->fills) - 1 : 63);
        } else if (e->len <= n && !wii_gx_opt_vc_check && !wii_gx_debug_xf && !wii_gx_debug_draw && (frame - e->checked < WII_GX_VC_RECHECK || g_vc.check_frame == frame + 1)) {
            xf_offsets(&g_plan, e->total);
            for (int i = 0; i < 9; i++) g_xfp[i] += (uint64_t)g_plan.xfp[i] * e->total;
            prof_mark(&g_run_tp, WII_GX_PROF_VERTEX, 0);
            e->used = frame;
            STREAM_AHEAD(p + e->len); STREAM_AHEAD(p + e->len + 32);     /* where run() goes on */
            g_plan.xf.nrm_unit = e->nrm_unit; g_plan.xf.nrm_same = e->nrm_same;
            g_plan.xf.has_box = g_plan.xf.in[WII_GX_XF_POS].cnt != 0;
            memcpy(g_plan.xf.box, e->box, sizeof e->box); g_tbox = (const float (*)[4])e->tbox;
            g_plan.xf.nchunk = e->nchunk;
            g_plan.xf.chunk = e->nchunk ? (const WiiXfChunk*)(const void*)(e->data + chunk_at(e->bytes, e->nidx)) : NULL;
            g_vc.fill = NULL; g_run_ready = 0;
            G.stats.draws += e->draws;
            G.stats.vc_hits++; G.stats.vc_hit_verts += e->total;
            xf_send(&g_plan, e->data, e->total, (const uint16_t*)(const void*)(e->data + e->bytes), e->nidx);
            prof_mark(&g_run_tp, WII_GX_PROF_BACKEND, 0);
            return e->len;
        }
    }
    return 0;
}

static void draw_run(const Reader* rd, const DrawSeg* in, int nin)
{
    DrawSeg seg[RUN_SEGS];
    int ns = 0; unsigned total = 0;
    for (int i = 0; i < nin; i++) {
        G.stats.draws++;
        if (in[i].prim >= 0xA8) { G.stats.approx[WII_GX_APPROX_PRIM]++; continue; }
        seg[ns++] = in[i]; total += in[i].count;
    }
    if (ns != nin) g_vc.fill = NULL;             /* lines / points in it: not kept (counted at every draw) */
    if (!ns) { g_run_ready = 0; return; }
    if (!g_run_ready) {
        if (!run_begin(rd)) return;
        if (G.map.ndrop) drop_colours(rd, seg, ns);
    }
    g_run_ready = 0;
    #define PROF_MARK(ph, minus) prof_mark(&g_run_tp, ph, minus)
    G.tv = grow(G.tv, &G.tv_cap, total, sizeof *G.tv);
    for (int i = 0; i < 9; i++) g_xfp[i] += (uint64_t)g_plan.xfp[i] * total;
    if (xf_wanted()) {
        if (wii_gx_opt_vtx_check) vtx_check(rd, seg[0].p, seg[0].count, NULL);   /* the plan only */
        if (xf_run(rd, seg, ns, total, &g_run_tp)) return;
        G.stats.xf_fallback++;
    }
    if (g_plan.fast && wii_gx_opt_fast_vtx && fast_vertices(&g_plan, seg, ns, G.tv)) {
        G.stats.vtx_fast += total;
        if (wii_gx_opt_vtx_check)
            for (int i = 0, b = 0; i < ns; b += seg[i].count, i++) vtx_check(rd, seg[i].p, seg[i].count, G.tv + b);
    } else {
        if (wii_gx_opt_vtx_check) vtx_check(rd, seg[0].p, seg[0].count, NULL);   /* the plan (G_dc) only */
        G.stats.vtx_ref += total;
        WiiPicaVtx* o = G.tv;
        for (int i = 0; i < ns; i++)
            for (unsigned k = 0; k < seg[i].count; k++) {
                RawVtx rv;
                read_vertex(rd, seg[i].p + (size_t)k * rd->size, &rv);
                transform(&rv, o++);
            }
    }
    PROF_MARK(WII_GX_PROF_VERTEX, 0);
    G.stats.verts += total;
    /* triangles as indices into the run's vertices (total <= 65535: RUN_VERTS, or one GX draw: 16-bit counts) */
    unsigned ntri = 0;
    for (int i = 0; i < ns; i++) ntri += seg_tris(seg[i].prim, seg[i].count);
    if (!ntri) return;
    G.idx = grow(G.idx, &G.idx_cap, (size_t)ntri * 3, sizeof *G.idx);
    uint16_t* o = G.idx;
    for (int i = 0, b = 0; i < ns; b += seg[i].count, i++) {
        if (!seg_tris(seg[i].prim, seg[i].count)) continue;
        o = seg_indices(o, seg[i].prim, seg[i].count, (unsigned)b);
        if (wii_gx_debug_draw)
            wii_gx_debug_draw(G.bp, G.kregs, G.xf[0x103F] & 15, &G.st, &G.map, seg[i].prim, seg[i].count, G.tv + b, seg[i].count);
    }
    G.stats.tris += ntri;
    PROF_MARK(WII_GX_PROF_INDEX, 0);
    efb_drawn_here();
    G.be.draw(G.be.user, &G.st, G.tv, total, G.idx, ntri * 3);
    PROF_MARK(WII_GX_PROF_BACKEND, 0);
    #undef PROF_MARK
}

/* ---------------------------------------------------------------- registers */
/* NaN / infinite matrix, projection and viewport values become 0: as a GPU command parameter they can stop the PICA for
 * good (3dbrew GPU/Pitfalls; hardware run 7 made it matter). Azahar and the CPU path only drew nothing or garbage. */
#define XF_NONFINITE(v) (((v) & 0x7F800000u) + 0x00800000u)      /* bit 31: exponent 255 */
static void xf_clean(uint32_t* d, unsigned n)
{
    for (unsigned i = 0; i < n; i++) if (XF_NONFINITE(d[i]) >> 31) { d[i] = 0; G.stats.xf_nonfinite++; }
}
static void xf_write(uint32_t addr, const uint8_t* words, unsigned cnt)
{
    if (addr + cnt <= WII_GX_XF_ROWS * 4) {      /* matrices: nearly all of it; all rows of a changed one go to the GPU */
        uint32_t *d = G.xf + addr, *const end = d + cnt, diff = 0, nf = 0;
        do { const uint32_t v = be32(words); words += 4; diff |= *d ^ v; nf |= XF_NONFINITE(v); *d++ = v; } while (d != end);
        if (__builtin_expect(nf >> 31, 0)) xf_clean(end - cnt, cnt);
        if (diff)                                /* the GPU transform's uniform mirror */
            for (unsigned r = addr >> 2; r <= (addr + cnt - 1) >> 2; r++) g_xf_dirty[r >> 5] |= 1u << (r & 31);
        return;
    }
    for (unsigned a = addr; a < addr + cnt; a++, words += 4) {
        if (a >= XF_SIZE) break;
        uint32_t v = be32(words);
        if ((a < 0x600 || (a >= 0x101A && a <= 0x1025)) && XF_NONFINITE(v) >> 31) { v = 0; G.stats.xf_nonfinite++; }
        if (G.xf[a] == v) continue;
        G.xf[a] = v;
        if (a < WII_GX_XF_ROWS * 4) g_xf_dirty[a >> 7] |= 1u << (a >> 2 & 31);
        else if (a >= 0x1000) {
            g_vgen++;                                                      /* registers (matrices are read live) */
            if (a >= 0x101A && a <= 0x1026) g_view_gen++;                  /* viewport, projection */
            if (a == 0x103F) G.state_dirty = 1;                            /* number of texgens */
        }
    }
}

/* The texture an EFB -> texture copy to RAM address d fills (iw x ih texels), kept until 64 other addresses
 * were copied to or drawn with later. Returns NULL if the backend has no storage for it (then it samples white). */
static struct EfbTex* efb_entry(uint32_t d)
{
    int i = 0;
    while (i < G.n_efb && G.efb[i].addr != d) i++;
    if (i == G.n_efb) {
        if (G.n_efb < EFB_DESTS) G.n_efb++;
        else {                                   /* the one that was copied to or drawn with the longest time ago */
            i = 0;
            for (int k = 1; k < G.n_efb; k++) if ((int32_t)(G.efb[k].used - G.efb[i].used) < 0) i = k;
        }
        WiiGxTex* t = &G.efb[i].tex;
        if (t->handle) held_draw_with(t);
        if (t->handle && G.be.tex_free) G.be.tex_free(G.be.user, t->handle);
        G.stats.efb_tex_bytes -= (uint64_t)t->w * t->h * 4 * (t->handle != NULL);
        copy_other_free(&G.efb[i]);
        memset(&G.efb[i], 0, sizeof G.efb[i]);
        G.efb[i].addr = d;
        memset(G.efb_filter, 0, sizeof G.efb_filter);
        for (int k = 0; k < G.n_efb; k++) G.efb_filter[efb_bit(G.efb[k].addr) >> 5] |= 1u << (efb_bit(G.efb[k].addr) & 31);
    }
    return &G.efb[i];
}
static WiiGxTex* efb_tex(struct EfbTex* e, unsigned iw, unsigned ih, int drawn)
{
    WiiGxTex* t = &e->tex;
    const int wide = t->handle && iw > 512 && t->iw > 512 && t->h == pot(ih);       /* only wii_gx_efb_row may have changed: */
    const unsigned tw = wide && !drawn ? t->w : efb_row(iw), th = pot(ih);           /* ... nothing is copied now, what it holds stays */
    if (tw > 1024 || th > 1024) return NULL;
    if (wide && G.be.efb_rows_same && t->w != tw) {     /* the same storage */
        held_draw_with(t);
        G.stats.efb_tex_bytes += (uint64_t)tw * th * 4 - (uint64_t)t->w * t->h * 4;
        t->w = tw;
    }
    if (!t->handle || t->w != tw || t->h != th) {
        /* World 2's heat haze copies 640x456 and 228x320 to one address in every frame: both textures stay, or each is made anew every time */
        if (t->handle) held_draw_with(t);
        const WiiGxTex was = *t;
        WiiGxTex* const o = &e->other;
        const int again = o->handle && o->h == th && (o->w == tw || (G.be.efb_rows_same && iw > 512 && o->iw > 512));
        const WiiGxTex have = *o;
        if (again) { G.stats.efb_tex_bytes -= (uint64_t)o->w * o->h * 4; memset(o, 0, sizeof *o); G.stats.copies_other++; }
        if (was.handle) {
            if (wii_gx_opt_copy_two && !was.px && !was.want_px) { copy_other_free(e); *o = was; e->other_used = (uint32_t)G.stats.frames; }     /* (texels for the CPU belong to the handle) */
            else { if (G.be.tex_free) G.be.tex_free(G.be.user, was.handle); G.stats.efb_tex_bytes -= (uint64_t)was.w * was.h * 4; }
        }
        memset(t, 0, sizeof *t);                 /* handle, data, px */
        t->fmt = WII_PICA_TEX_RGBA8;             /* a render target on the PICA */
        memset(t->avg, 255, 4);
        if (again) { t->handle = have.handle; t->data = have.data; }
        else if (G.be.copy_alloc) t->handle = G.be.copy_alloc(G.be.user, tw, th);
        else if (G.be.tex_alloc) t->handle = G.be.tex_alloc(G.be.user, tw, th, WII_PICA_TEX_RGBA8, &t->data);
        t->w = tw; t->h = th;
        if (t->handle) G.stats.efb_tex_bytes += (uint64_t)tw * th * 4;
    }
    t->iw = iw; t->ih = ih;
    G.stats.efb_copies++;
    G.stats.approx[WII_GX_APPROX_TEX_EFB]++;
    G.state_dirty = 1;                           /* a bound texture may have been replaced */
    return t->handle ? t : NULL;
}

static size_t run(const uint8_t* buf, size_t n, int depth, uint32_t ga);
static int rec_again(void)                       /* the left-out frame once more, up to and with the copy it is at; 1: that copy is made */
{
    const size_t top = g_rec.top;
    memcpy(G.cp, g_rec.at->cp, sizeof G.cp); memcpy(G.xf, g_rec.at->xf, sizeof G.xf); memcpy(G.bp, g_rec.at->bp, sizeof G.bp);
    memcpy(G.kregs, g_rec.at->kregs, sizeof G.kregs); G.bpmask = g_rec.at->bpmask;
    for (size_t i = 0; i < g_rec.n_old; i++) {
        const struct RecTlut* o = &g_rec.old[i];
        free(G.tlut[o->tmem].data);
        G.tlut[o->tmem].data = o->data; G.tlut[o->tmem].len = o->len; G.tlut[o->tmem].hash = o->hash;
    }
    g_rec.n_old = 0;
    g_vgen++; g_view_gen++; g_tev_dirty = 1; G.state_dirty = 1;       /* everything new, as in wii_gx_init */
    g_xf_dirty[0] = g_xf_dirty[1] = ~0u; g_xf_dirty[2] = 3u;
    G.frame_open = 0;
    g_rec.redo = 1; g_rec.seen = 0; wii_gx_must_draw = 1;
    volatile int made = 0;
    switch (setjmp(g_rec.back)) {                /* efb_copy comes back here */
    case 0:
        run(g_rec.b, g_rec.len, 0, 0);
        run(g_rec.buf + g_rec.from, g_rec.n - g_rec.from, 0, 0);
        break;
    case 1: made = 1; break;
    default: break;
    }
    wii_gx_must_draw = 0; g_rec.redo = 0; g_rec.top = top;
    rec_end();
    if (made && G.drawing) G.stats.redone++; else G.stats.redo_failed++;
    return made;
}
static int copy_is_new(uint32_t addr)            /* no copy to it lately: the game makes it once */
{
    for (int i = 0; i < G.n_efb; i++) if (G.efb[i].addr == addr) return (uint32_t)G.stats.frames - G.efb[i].last > COPY_REGULAR;
    return 1;
}
static void copy_seen(uint32_t addr)
{
    for (int i = 0; i < G.n_efb; i++) if (G.efb[i].addr == addr) { G.efb[i].last = G.efb[i].used = (uint32_t)G.stats.frames; return; }
}

static void copy_note(uint32_t* to, uint32_t addr, const WiiGxCopy* c)
{
    to[0] = addr; to[1] = (uint32_t)c->w << 16 | (uint32_t)c->h; to[2] = (uint32_t)G.stats.frames;
}

static void efb_copy(uint32_t v)                 /* new sizes of the texture it fills: efb_tex makes update_state look */
{
    WiiGxCopy c;
    const uint32_t tl = G.bp[0x49], wh = G.bp[0x4A];
    c.x = (int)(tl & 0x3FF); c.y = (int)((tl >> 10) & 0x3FF);
    c.w = (int)(wh & 0x3FF) + 1; c.h = (int)((wh >> 10) & 0x3FF) + 1;
    c.to_xfb = (v >> 14) & 1;
    c.dest = (G.bp[0x4B] & 0xFFFFFF) << 5;
    const int clear = (v >> 11) & 1;
    const uint32_t ar = G.bp[0x4F], gb = G.bp[0x50], pe = G.bp[0x41];
    c.clear_rgba[0] = (uint8_t)(ar & 0xFF); c.clear_rgba[1] = (uint8_t)((gb >> 8) & 0xFF); c.clear_rgba[2] = (uint8_t)(gb & 0xFF); c.clear_rgba[3] = (uint8_t)((ar >> 8) & 0xFF);
    c.clear_rgb = clear && ((pe >> 3) & 1); c.clear_a = clear && ((pe >> 4) & 1); c.clear_z = clear && (G.bp[0x40] & 0x10);
    c.clear_zval = G.bp[0x51] & 0xFFFFFF;
    c.half = !c.to_xfb && ((v >> 9) & 1);
    c.fmt = (v >> 4 & 7) | (v & 8);
    c.tex = NULL; c.is_clear = 0;
    c.cx = c.px = c.x; c.cy = c.py = c.y; c.cw = c.pw = c.w; c.ch = c.ph = c.h;
    const uint32_t dest = c.dest & 0x3FFFFFFF;
    if (g_rec.on) {
        if (c.to_xfb) { if (g_rec.redo) longjmp(g_rec.back, 2); rec_end(); }     /* 2: the copy did not come (a display list has changed) */
        else if (g_rec.redo) g_rec.seen++;
        else {
            g_rec.copies++;
            if (copy_is_new(dest) && rec_again()) { copy_note(G.stats.redo_last, dest, &c); return; }
        }
    }
    if (!c.to_xfb && G.frame_open && !G.drawing && copy_is_new(dest)) { G.stats.copies_lost++; copy_note(G.stats.lost_last, dest, &c); }
    const uint64_t t0 = wii_gx_clock ? wii_gx_clock() : 0;
    const int drawn = G.frame_open && G.drawing;
    struct EfbTex* const e = c.to_xfb ? NULL : efb_entry(dest);
    const int same = drawn && copy_skip(&c, e, c.fmt);
    if (e) {
        if (!same && (drawn || !e->is_flat)) {
            const uint64_t had = G.stats.efb_tex_bytes; const void* const hnd = e->tex.handle;
            c.tex = efb_tex(e, c.half ? (c.w + 1) / 2 : c.w, c.half ? (c.h + 1) / 2 : c.h, drawn);
            if (!c.tex || (!drawn && (hnd != e->tex.handle || had != G.stats.efb_tex_bytes))) e->content = 0;
            e->tex.id = e->content ? e->content ^ 0xEFB : 0;
            e->tex.part = (uint8_t)(c.tex && drawn && e->now_part);
            if (e->tex.part) { e->tex.part_x0 = e->part[0]; e->tex.part_y0 = e->part[1]; e->tex.part_x1 = e->part[2]; e->tex.part_y1 = e->part[3]; }
            e->now_part = 0;
            if (c.tex && e->tile && drawn) { c.tex->want_px = 2; c.tex->px_tile_next = e->tile; }
        }
        copy_seen(dest);
    }
    if (!drawn) copy_left_out(&c);
    if (e && c.tex && (c.pw <= 0 || c.ph <= 0)) { c.tex->lost = 0; c.tex = NULL; if (c.is_clear) goto done; }    /* the texture is right as it is */
    if (G.be.copy && !(same && c.is_clear)) G.be.copy(G.be.user, &c, drawn);
done:
    if (c.tex && c.tex->data && drawn) c.tex->px_gen++;      /* (the software backend) */
    if (e && e->tile) { if (c.tex && c.tex->data && drawn) tile_take(e->tile, dest, c.tex, c.tex->data); e->tile = 0; }
    if (wii_gx_clock) G.stats.prof_raw[WII_GX_PROF_COPY] += wii_gx_clock() - t0;
    if (c.to_xfb) {
        if (c.clear_rgb || c.clear_a) g_clr.rgb = (uint32_t)c.clear_rgba[0] << 16 | (uint32_t)c.clear_rgba[1] << 8 | c.clear_rgba[2];
        if (c.clear_rgb || c.clear_a) g_clr.a = c.clear_rgba[3];
        if (c.clear_z) g_clr.z = c.clear_zval;
        if (!drawn) g_clr.left_out = 1;
        if (G.rect_x != c.x || G.rect_y != c.y || G.rect_w != c.w || G.rect_h != c.h) { g_vgen++; g_view_gen++; }
        G.rect_x = c.x; G.rect_y = c.y; G.rect_w = c.w; G.rect_h = c.h;
        G.stats.frames++;
        G.frame_open = 0;
        G.state_dirty = 1;                       /* textures are re-checked once per frame */
    }
    if (g_rec.redo && g_rec.seen == g_rec.copies) longjmp(g_rec.back, 1);
}

static void load_tlut(uint32_t v)
{
    const uint32_t addr = (G.bp[0x64] & 0xFFFFFF) << 5;
    const unsigned tmem = v & 0x3FF, count = (v >> 10) & 0x7FF;
    const uint32_t len = count * 32;
    wii_gx_ram_kind = WII_GX_RAM_TLUT;
    const uint8_t* src = len ? ram_ptr(addr, len) : NULL;
    if (!src && len) { G.stats.approx[WII_GX_APPROX_RAM]++; return; }
    if (g_rec.on && !g_rec.redo && !(g_rec.saved[tmem >> 5] >> (tmem & 31) & 1)) {       /* the one before, if the frame runs again */
        g_rec.old = grow(g_rec.old, &g_rec.cap_old, g_rec.n_old + 1, sizeof *g_rec.old);
        g_rec.old[g_rec.n_old++] = (struct RecTlut){ tmem, G.tlut[tmem].data, G.tlut[tmem].len, G.tlut[tmem].hash };
        g_rec.saved[tmem >> 5] |= 1u << (tmem & 31);
        G.tlut[tmem].data = NULL; G.tlut[tmem].len = 0;
    }
    if (G.tlut[tmem].len < len || !G.tlut[tmem].data) {
        uint8_t* p = realloc(G.tlut[tmem].data, len ? len : 1);
        if (!p) return;
        G.tlut[tmem].data = p;
    }
    if (len) memcpy(G.tlut[tmem].data, src, len);
    G.tlut[tmem].len = len;
    G.tlut[tmem].hash = hash_bytes(G.tlut[tmem].data, len) ^ len;
    G.state_dirty = 1;
}

/* what a BP register needs besides being stored; BP_TEV: exactly the registers tev_map_cached keys on */
enum { BP_TEV = 1, BP_SPECIAL = 2 };
#define T8 BP_TEV, BP_TEV, BP_TEV, BP_TEV, BP_TEV, BP_TEV, BP_TEV, BP_TEV
static const uint8_t bp_class[256] = {
    [0x00] = BP_TEV, [0x28] = T8, [0xC0] = T8, T8, T8, T8, [0xF6] = T8,
    [0xE0] = BP_TEV | BP_SPECIAL, BP_TEV | BP_SPECIAL, BP_TEV | BP_SPECIAL, BP_TEV | BP_SPECIAL,
             BP_TEV | BP_SPECIAL, BP_TEV | BP_SPECIAL, BP_TEV | BP_SPECIAL, BP_TEV | BP_SPECIAL,
    [0x52] = BP_SPECIAL, [0x65] = BP_SPECIAL, [0x72] = BP_SPECIAL, [0x74] = BP_SPECIAL, [0x75] = BP_SPECIAL, [0x66] = BP_SPECIAL, [0xFE] = BP_SPECIAL };
#undef T8
/* BP 0x75 (wii_drawskip.h): the game does not draw its scene in the picture that starts here. The rest of it is read and not drawn; no
 * drawing after all (rec_start): there is nothing to draw it from. */
static void leave_out(void)
{
    if (G.frame_open) { G.stats.game_left_late += (uint64_t)G.drawing; return; }     /* something was drawn before it: must not happen */
    G.frame_open = 1; G.drawing = 0; g_clr.left_out = 1; G.stats.game_left++;
}
static void bp_special(unsigned reg, uint32_t val)
{
    if (reg == 0xFE) { G.bpmask = val; return; }
    if (reg >= 0xE0 && reg <= 0xE7 && ((val >> 23) & 1)) {
        if (G.kregs[reg - 0xE0] != val) { G.kregs[reg - 0xE0] = val; G.state_dirty = 1; g_tev_dirty = 1; }
        G.bpmask = 0xFFFFFF;
        return;
    }
    val = (G.bp[reg] & ~G.bpmask & 0xFFFFFF) | (val & G.bpmask);
    G.bpmask = 0xFFFFFF;
    if (G.bp[reg] != val) { G.bp[reg] = val; G.state_dirty = 1; g_tev_dirty |= bp_class[reg] & BP_TEV; }
    if (reg == 0x65) load_tlut(val);                     /* these act on every write */
    else if (reg == 0x52) { G.state_dirty = 1; efb_copy(val); }
    else if (reg == 0x72) tile_blit(val);
    else if (reg == 0x74) tile_source(val);
    else if (reg == 0x75) leave_out();
    else if (reg == 0x66) G.state_dirty = 1;             /* texture cache invalidate */
}
static inline void bp_write(uint32_t w)
{
    const unsigned reg = w >> 24, cls = bp_class[reg];
    const uint32_t val = w & 0xFFFFFF;
    if (__builtin_expect((cls & BP_SPECIAL) || G.bpmask != 0xFFFFFF, 0)) { bp_special(reg, val); return; }
    const uint32_t diff = G.bp[reg] ^ val;
    if (!diff) return;
    G.bp[reg] = val; G.state_dirty = 1;
    if (reg || (diff & ~BP_GEN_CULL)) g_tev_dirty |= cls & BP_TEV;
}

/* Returns bytes consumed; stops early (returns the offset) at a command that does not fit. */
static size_t run(const uint8_t* buf, size_t n, int depth, uint32_t ga)   /* ga: where buf is in guest RAM (depth > 0) */
{
    size_t o = 0;
    while (o < n) {
        const unsigned op = buf[o];
        STREAM_AHEAD(buf + o + 64);
        if (!depth) g_rec.top = o;
        if (op == 0x61) {                            /* most commands: runs of them */
            if (o + 5 > n) return o;
            do { bp_write(be32(buf + o + 1)); o += 5; } while (o + 5 <= n && buf[o] == 0x61);
            continue;
        }
        if (op == 0x00) {                            /* padding, up to 31 bytes a list */
            o++;
            for (uint32_t w; o + 4 <= n; o += 4) { memcpy(&w, buf + o, 4); if (w) break; }
            while (o < n && buf[o] == 0) o++;
            continue;
        }
        if (op == 0x48) { o++; continue; }
        if (op == 0x08) {
            if (o + 6 > n) return o;
            const unsigned reg = buf[o + 1];
            const uint32_t v = be32(buf + o + 2);
            if (G.cp[reg] != v) { G.cp[reg] = v; g_vgen++; }
            o += 6;
        } else if (op == 0x10) {
            if (o + 5 > n) return o;
            const uint32_t w = be32(buf + o + 1);
            const unsigned cnt = ((w >> 16) & 15) + 1;
            if (o + 5 + 4 * cnt > n) return o;
            xf_write(w & 0xFFFF, buf + o + 5, cnt); o += 5 + 4 * cnt;
        } else if (op == 0x20 || op == 0x28 || op == 0x30 || op == 0x38) {
            if (o + 5 > n) return o;
            const uint32_t w = be32(buf + o + 1);
            const unsigned arr = 12 + (op - 0x20) / 8;
            const unsigned idx = w >> 16, cnt = ((w >> 12) & 15) + 1, addr = w & 0xFFF;
            wii_gx_ram_kind = WII_GX_RAM_XF_LOAD;
            const uint8_t* src = ram_ptr(G.cp[0xA0 + arr] + idx * G.cp[0xB0 + arr], 4 * cnt);
            if (src) xf_write(addr, src, cnt); else G.stats.approx[WII_GX_APPROX_RAM]++;
            o += 5;
        } else if (op == 0x40) {
            if (o + 9 > n) return o;
            const uint32_t addr = be32(buf + o + 1), size = be32(buf + o + 5);
            o += 9;
            wii_gx_ram_kind = WII_GX_RAM_DLIST;
            const uint8_t* body = size ? ram_ptr(addr, size) : NULL;
            if (!body) { if (size) G.stats.approx[WII_GX_APPROX_RAM]++; }
            else if (depth < 4) run(body, size, depth + 1, addr);
        } else if (op & 0x80) {
            if (o + 3 > n) return o;
            const unsigned fmt = op & 7;
            const Reader* rd = vertex_reader(fmt);
            g_vc.fill = NULL; g_run_ready = 0;
            DrawSeg seg[RUN_SEGS]; size_t used = 0; int ns = 0, side = 0; unsigned total = 0;     /* the run, taken apart once */
            if ((op & 0xF8) < 0xA8) {
                if (!run_begin(rd)) {            /* a left-out frame: nothing but its length */
                    ns = segs_at(rd, buf + o, n - o, seg, &used);
                    if (!ns) return o;
                    G.stats.draws += (unsigned)ns;
                    o += used;
                    continue;
                }
                const int dead = wii_gx_opt_skip && G.dead_may;
                side = wii_gx_opt_skip && beside();
                /* a mask drawn into the EFB's alpha (Mario behind something): where, while the rest is known */
                const int mask = wii_gx_opt_skip && !side && G.st.write_a && !G.st.write_rgb && !G.st.zwrite;
                g_alpha_box = 0;
                if (G.map.ndrop || side || dead || mask) {
                    ns = segs_at(rd, buf + o, n - o, seg, &used);
                    if (!ns) { g_run_ready = 0; return o; }
                    for (int i = 0; i < ns; i++) total += seg[i].count;
                    if (dead && run_dead(rd, seg, ns, total)) { G.stats.draws += (unsigned)ns; G.stats.dead_draws++; g_run_ready = 0; o += used; continue; }
                    if (mask) { run_box(seg, ns, total, MASK_VERTS); g_alpha_box = g_box_ok; g_box_ok = 0; }
                    if (G.map.ndrop) drop_colours(rd, seg, ns);
                }
            }
            g_side.seg = side ? seg : NULL; g_side.ns = ns; g_side.total = total;
            if (depth && g_vc.on && g_run_ready) {
                const size_t len = vc_draw(rd, buf + o, n - o, ga + (uint32_t)o);
                if (len) { o += len; continue; }
            }
            /* the run: this draw and the draws of the same format right after it (draw_run) */
            if (!ns) ns = segs_at(rd, buf + o, n - o, seg, &used);
            if (!ns) { g_run_ready = 0; g_vc.fill = NULL; return o; }   /* the first draw does not fit: wait for the rest */
            g_vc.fill_len = (uint32_t)used;
            draw_run(rd, seg, ns);
            o += used;
        } else {
            if (getenv("WII_GX_DEBUG")) {
                fprintf(stderr, "wii_gx: unknown opcode 0x%02X at %zu of %zu (depth %d, total bytes %llu); before:", op, o, n, depth, (unsigned long long)G.stats.bytes);
                for (size_t i = o >= 48 ? o - 48 : 0; i < o + 16 && i < n; i++) fprintf(stderr, "%s%02X", i == o ? " |" : " ", buf[i]);
                fprintf(stderr, "\n");
            }
            if (depth) { G.stats.dl_unparsed++; return n; }   /* a called list that does not parse: skip its rest */
            G.stats.bad_opcode++;
            G.stats.bytes_dropped += n - o;
            return (size_t)-1;                         /* top level: the stream position is lost */
        }
    }
    return o;
}

void wii_gx_run(const uint8_t* data, size_t len)
{
    G.stats.bytes += len;
    const uint8_t* buf = data;
    size_t n = len;
    if (G.carry_len) {
        G.carry = grow(G.carry, &G.carry_cap, G.carry_len + len, 1);
        memcpy(G.carry + G.carry_len, data, len);
        buf = G.carry; n = G.carry_len + len;
    }
    g_rec.buf = buf; g_rec.n = n; g_rec.from = 0;
    const size_t used = run(buf, n, 0, 0);
    if (used == (size_t)-1) { G.carry_len = 0; rec_end(); return; }
    if (g_rec.on) {                              /* this buffer's part of the left-out frame */
        const size_t k = used - g_rec.from;
        if (g_rec.len + k > REC_MOST) { rec_end(); G.stats.redo_failed++; }
        else if (k) {
            g_rec.b = grow(g_rec.b, &g_rec.cap, g_rec.len + k, 1);
            memcpy(g_rec.b + g_rec.len, buf + g_rec.from, k); g_rec.len += k;
            if (g_rec.len > G.stats.redo_bytes) G.stats.redo_bytes = g_rec.len;
        }
    }
    const size_t rest = n - used;
    if (rest) {
        if (buf == G.carry) { if (used) memmove(G.carry, G.carry + used, rest); }   /* used 0: a big command still arriving */
        else { G.carry = grow(G.carry, &G.carry_cap, rest, 1); memcpy(G.carry, buf + used, rest); }
    }
    G.carry_len = rest;
}
