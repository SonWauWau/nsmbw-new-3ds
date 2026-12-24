/* wii_gx_texfast.h - the way of a GX texture to the PICA, fast (2026-12-23, "fix micro stutters"): the same bytes as wii_gx.c's plain
 * wii_gx_decode_texture, wii_gx_pick_format, wii_gx_tile and wii_gx_tile_mips (test_wii_gx_texfast.c compares). Those go texel by texel: a few
 * textures that come into view cost several frames (Azahar: 3 textures, 110 ms). Little-endian hosts only (both are).
 * Part of wii_gx.c (static functions). lin, pal: aligned to 4 bytes. A texel is one word: R | G << 8 | B << 16 | A << 24. */
#ifndef WII_GX_TEXFAST_H
#define WII_GX_TEXFAST_H
#include "wii_gx.h"
#include <string.h>
static uint32_t tf_r5[32], tf_g5[32], tf_b5[32], tf_g6[64], tf_a3[8];
static int tf_ready;
static void tf_init(void)
{
    for (unsigned i = 0; i < 32; i++) { tf_r5[i] = i * 255 / 31; tf_g5[i] = tf_r5[i] << 8; tf_b5[i] = tf_r5[i] << 16; }
    for (unsigned i = 0; i < 64; i++) tf_g6[i] = (i * 255 / 63) << 8;
    for (unsigned i = 0; i < 8; i++) tf_a3[i] = (i * 255 / 7) << 24;
    tf_ready = 1;
}
static inline uint32_t tf_be2(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return (uint32_t)(uint16_t)(v >> 8 | v << 8); }
static inline uint32_t tf_w565(uint32_t v) { return tf_r5[v >> 11] | tf_g6[v >> 5 & 63] | tf_b5[v & 31] | 0xFF000000u; }
static inline uint32_t tf_w5a3(uint32_t v)
{
    if (v & 0x8000) return tf_r5[v >> 10 & 31] | tf_g5[v >> 5 & 31] | tf_b5[v & 31] | 0xFF000000u;
    return (v >> 8 & 15) * 0x11u | (v >> 4 & 15) * 0x1100u | (v & 15) * 0x110000u | tf_a3[v >> 12];
}
static inline uint32_t tf_third(uint32_t x) { return x * 43691u >> 17; }       /* x / 3, x < 2^16 */
static void tf_cmpr4(const uint8_t* s, uint32_t* d, size_t st)                  /* 4 x 4 texels, 8 bytes */
{
    const uint32_t c0 = tf_be2(s), c1 = tf_be2(s + 2);
    uint32_t p[4]; p[0] = tf_w565(c0); p[1] = tf_w565(c1);
    const uint32_t r0 = p[0] & 255, g0 = p[0] >> 8 & 255, b0 = p[0] >> 16 & 255, r1 = p[1] & 255, g1 = p[1] >> 8 & 255, b1 = p[1] >> 16 & 255;
    if (c0 > c1) {
        p[2] = tf_third(2 * r0 + r1) | tf_third(2 * g0 + g1) << 8 | tf_third(2 * b0 + b1) << 16 | 0xFF000000u;
        p[3] = tf_third(r0 + 2 * r1) | tf_third(g0 + 2 * g1) << 8 | tf_third(b0 + 2 * b1) << 16 | 0xFF000000u;
    } else { p[2] = (r0 + r1) >> 1 | (g0 + g1) >> 1 << 8 | (b0 + b1) >> 1 << 16 | 0xFF000000u; p[3] = 0; }
    for (unsigned y = 0; y < 4; y++, d += st) {
        const unsigned v = s[4 + y];
        d[0] = p[v >> 6]; d[1] = p[v >> 4 & 3]; d[2] = p[v >> 2 & 3]; d[3] = p[v & 3];
    }
}
static void tf_block(const uint8_t* b, unsigned fmt, const uint32_t* pal, uint32_t* d, size_t st)       /* one whole block */
{
    switch (fmt) {
    case 0: for (unsigned y = 0; y < 8; y++, d += st) for (unsigned x = 0; x < 8; x += 2) { const uint32_t v = *b++; d[x] = (v >> 4) * 0x11111111u; d[x + 1] = (v & 15) * 0x11111111u; } break;
    case 8: for (unsigned y = 0; y < 8; y++, d += st) for (unsigned x = 0; x < 8; x += 2) { const uint32_t v = *b++; d[x] = pal[v >> 4]; d[x + 1] = pal[v & 15]; } break;
    case 1: for (unsigned y = 0; y < 4; y++, d += st) for (unsigned x = 0; x < 8; x++) d[x] = *b++ * 0x01010101u; break;
    case 9: for (unsigned y = 0; y < 4; y++, d += st) for (unsigned x = 0; x < 8; x++) d[x] = pal[*b++]; break;
    case 2: for (unsigned y = 0; y < 4; y++, d += st) for (unsigned x = 0; x < 8; x++) { const uint32_t v = *b++; d[x] = (v & 15) * 0x111111u | (v >> 4) * 0x11000000u; } break;
    case 3: for (unsigned y = 0; y < 4; y++, d += st) for (unsigned x = 0; x < 4; x++, b += 2) d[x] = b[1] * 0x010101u | (uint32_t)b[0] << 24; break;
    case 4: for (unsigned y = 0; y < 4; y++, d += st) for (unsigned x = 0; x < 4; x++, b += 2) d[x] = tf_w565(tf_be2(b)); break;
    case 5: for (unsigned y = 0; y < 4; y++, d += st) for (unsigned x = 0; x < 4; x++, b += 2) d[x] = tf_w5a3(tf_be2(b)); break;
    case 10: for (unsigned y = 0; y < 4; y++, d += st) for (unsigned x = 0; x < 4; x++, b += 2) d[x] = pal[tf_be2(b) & 0x3FFF]; break;
    case 6: for (unsigned y = 0; y < 4; y++, d += st) for (unsigned x = 0; x < 4; x++, b += 2) d[x] = b[1] | (uint32_t)b[32] << 8 | (uint32_t)b[33] << 16 | (uint32_t)b[0] << 24; break;
    default: tf_cmpr4(b, d, st); tf_cmpr4(b + 8, d + 4, st); tf_cmpr4(b + 16, d + 4 * st, st); tf_cmpr4(b + 24, d + 4 * st + 4, st); break;
    }
}
static int wii_gx_decode_fast(const uint8_t* src, unsigned fmt, unsigned w, unsigned h, const uint8_t (*pal)[4], uint8_t* out)
{
    static const uint8_t dim[16][3] = {[0] = {8, 8, 32}, [1] = {8, 4, 32}, [2] = {8, 4, 32}, [3] = {4, 4, 32}, [4] = {4, 4, 32}, [5] = {4, 4, 32}, [6] = {4, 4, 64}, [8] = {8, 8, 32},
                                       [9] = {8, 4, 32}, [10] = {4, 4, 32}, [14] = {8, 8, 32}};      /* texels, bytes of a block */
    if (fmt > 15 || !dim[fmt][0]) return 0;
    if (!tf_ready) tf_init();
    const unsigned bw = dim[fmt][0], bh = dim[fmt][1];
    uint32_t* const o = (uint32_t*)(void*)out;
    const uint32_t* const p = (const uint32_t*)(const void*)pal;
    for (unsigned y = 0; y < h; y += bh)
        for (unsigned x = 0; x < w; x += bw, src += dim[fmt][2]) {
            uint32_t* const d = o + (size_t)y * w + x;
            if (x + bw <= w && y + bh <= h) { tf_block(src, fmt, p, d, w); continue; }
            uint32_t t[64];
            tf_block(src, fmt, p, t, bw);
            for (unsigned j = 0; j < bh && y + j < h; j++) memcpy(d + (size_t)j * w, t + (size_t)j * bw, 4u * (bw < w - x ? bw : w - x));
        }
    return 1;
}

static unsigned wii_gx_pick_fast(const uint8_t* lin, size_t n, uint8_t avg[4])
{
    const uint32_t* p = (const uint32_t*)(const void*)lin;
    uint32_t all = 0xFFFFFFFFu, grey = 0, n4 = 0, n5 = 0, n6 = 0, bin = 0;          /* bits that differ from what a format can hold */
    uint64_t s[4] = {0, 0, 0, 0};
    for (size_t i = 0; i < n;) {
        const size_t e = n - i > 256 ? i + 256 : n;       /* 256 x 255 fits a half word */
        uint32_t a = 0, b = 0;
        if (grey && (n4 & 0x000F0F0Fu) && (n5 & 0x00070007u)) {        /* only RGB8 or RGBA8 is left (or RGBA5551 is out as well): the alpha decides */
            for (; i < e; i++) { const uint32_t w = p[i]; a += w & 0x00FF00FFu; b += w >> 8 & 0x00FF00FFu; all &= w; }
        } else for (uint32_t was = ~p[i]; i < e; i++) {
            const uint32_t w = p[i];
            a += w & 0x00FF00FFu; b += w >> 8 & 0x00FF00FFu;
            if (w == was) continue;
            was = w; all &= w; grey |= (w ^ w >> 8) & 0xFFFFu; n4 |= w ^ w >> 4; n5 |= w ^ w >> 5; n6 |= w ^ w >> 6; bin |= w ^ w >> 1;
        }
        s[0] += a & 0xFFFF; s[2] += a >> 16; s[1] += b & 0xFFFF; s[3] += b >> 16;
    }
    if (avg) for (int k = 0; k < 4; k++) avg[k] = n ? (uint8_t)((s[k] + n / 2) / n) : 255;
    if (!wii_gx_opt_small_formats) return WII_PICA_TEX_RGBA8;
    const int opaque = all >> 24 == 255 || !n, bad4_rgb = (n4 & 0x000F0F0Fu) != 0, bad4_a = (n4 & 0x0F000000u) != 0, bad5_rb = (n5 & 0x00070007u) != 0;
    if (!grey && !bad4_rgb && opaque) return WII_PICA_TEX_L4;
    if (!grey && !bad4_rgb && !bad4_a) return WII_PICA_TEX_LA4;
    if (!grey) return opaque ? WII_PICA_TEX_L8 : WII_PICA_TEX_LA8;
    if (opaque && !bad5_rb && !(n6 & 0x0300u)) return WII_PICA_TEX_RGB565;
    if (!(bin & 0x7F000000u) && !bad5_rb && !(n5 & 0x0700u)) return WII_PICA_TEX_RGBA5551;
    if (!bad4_rgb && !bad4_a) return WII_PICA_TEX_RGBA4;
    return opaque ? WII_PICA_TEX_RGB8 : WII_PICA_TEX_RGBA8;
}

/* 64 texels in the PICA's order -> their bytes. t: 16-bit formats of a smaller level (rounded): the four channels' tables, else NULL */
static uint8_t* tf_put64(const uint32_t* q, uint8_t* o, unsigned fmt, const uint16_t (*t)[256])
{
    uint32_t* d = (uint32_t*)(void*)o;
    #define PAIRS(V) do { for (int i = 0; i < 64; i += 2) { uint32_t w = q[i]; const uint32_t lo = (V); w = q[i + 1]; const uint32_t hi = (V); *d++ = lo | hi << 16; } } while (0)
    if (t) switch (fmt) {
        case WII_PICA_TEX_LA4: for (int i = 0; i < 64; i++) *o++ = (uint8_t)(t[0][q[i] & 255] | t[3][q[i] >> 24]); return o;
        case WII_PICA_TEX_L4: for (int i = 0; i < 64; i += 2) *o++ = (uint8_t)(t[0][q[i] & 255] | t[0][q[i + 1] & 255] << 4); return o;
        default: PAIRS((uint32_t)(t[0][w & 255] | t[1][w >> 8 & 255] | t[2][w >> 16 & 255] | t[3][w >> 24])); return (uint8_t*)d;
    }
    switch (fmt) {
    case WII_PICA_TEX_RGBA8: for (int i = 0; i < 64; i++) *d++ = __builtin_bswap32(q[i]); break;
    case WII_PICA_TEX_RGB8:                                  /* B G R: four texels are three words */
        for (int i = 0; i < 64; i += 4) {
            const uint32_t a = __builtin_bswap32(q[i]) >> 8, b = __builtin_bswap32(q[i + 1]) >> 8, c = __builtin_bswap32(q[i + 2]) >> 8, e = __builtin_bswap32(q[i + 3]) >> 8;
            *d++ = a | b << 24; *d++ = b >> 8 | c << 16; *d++ = c >> 16 | e << 8;
        }
        break;
    case WII_PICA_TEX_RGBA5551: PAIRS((w & 0xF8) << 8 | (w >> 5 & 0x7C0) | (w >> 18 & 0x3E) | w >> 31); break;
    case WII_PICA_TEX_RGB565: PAIRS((w & 0xF8) << 8 | (w >> 5 & 0x7E0) | (w >> 19 & 0x1F)); break;
    case WII_PICA_TEX_RGBA4: PAIRS((w & 0xF0) << 8 | (w >> 4 & 0xF00) | (w >> 16 & 0xF0) | w >> 28); break;
    case WII_PICA_TEX_LA8: PAIRS(w >> 24 | (w & 0xFF) << 8); break;
    case WII_PICA_TEX_L8: for (int i = 0; i < 64; i += 4) *d++ = (q[i] & 255) | (q[i + 1] & 255) << 8 | (q[i + 2] & 255) << 16 | q[i + 3] << 24; break;
    case WII_PICA_TEX_LA4: for (int i = 0; i < 64; i++) *o++ = (uint8_t)((q[i] & 0xF0) | q[i] >> 28); return o;
    case WII_PICA_TEX_L4: for (int i = 0; i < 64; i += 2) *o++ = (uint8_t)((q[i] >> 4 & 15) | (q[i + 1] & 0xF0)); return o;
    default: return o + wii_gx_pica_bytes(fmt, 8, 8);
    }
    return (uint8_t*)d;
}
static void tf_tile(const uint32_t* lin, unsigned iw, unsigned ih, uint8_t* o, unsigned w, unsigned h, unsigned fmt, const uint16_t (*t)[256])
{
    static const uint8_t mx[64] = {0, 1, 0, 1, 2, 3, 2, 3, 0, 1, 0, 1, 2, 3, 2, 3, 4, 5, 4, 5, 6, 7, 6, 7, 4, 5, 4, 5, 6, 7, 6, 7, 0, 1, 0, 1, 2, 3, 2, 3, 0, 1, 0, 1, 2, 3, 2, 3, 4, 5, 4, 5, 6, 7, 6, 7, 4, 5, 4, 5, 6, 7, 6, 7},
                         my[64] = {0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3, 0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3, 4, 4, 5, 5, 4, 4, 5, 5, 6, 6, 7, 7, 6, 6, 7, 7, 4, 4, 5, 5, 4, 4, 5, 5, 6, 6, 7, 7, 6, 6, 7, 7};
    int32_t off[64];
    for (int i = 0; i < 64; i++) off[i] = (int32_t)mx[i] - (int32_t)my[i] * (int32_t)iw;       /* the PICA's rows go up */
    for (unsigned k = 0; k < h; k += 8) {
        const unsigned y0 = h - 1 - k;                       /* the lowest of these 8 rows in lin */
        for (unsigned x0 = 0; x0 < w; x0 += 8) {
            uint32_t q[64];
            if (y0 < ih && x0 + 8 <= iw) { const uint32_t* const s = lin + (size_t)y0 * iw + x0; for (int i = 0; i < 64; i += 2) { q[i] = s[off[i]]; q[i + 1] = s[off[i] + 1]; } }
            else for (int i = 0; i < 64; i++) {              /* beside the texture: its last row / column goes on */
                const unsigned x = x0 + mx[i], y = y0 - my[i];
                q[i] = lin[(size_t)(y < ih ? y : ih - 1) * iw + (x < iw ? x : iw - 1)];
            }
            o = tf_put64(q, o, fmt, t);
        }
    }
}
static void wii_gx_tile_fast(const uint8_t* lin, unsigned iw, unsigned ih, uint8_t* tiled, unsigned w, unsigned h, unsigned fmt)
{
    tf_tile((const uint32_t*)(const void*)lin, iw, ih, tiled, w, h, fmt, NULL);
}

static void tf_halve(uint32_t* p, unsigned* iw, unsigned* ih)   /* in place, wii_gx.c's; the mean of 4 texels, rounded */
{
    const unsigned w = *iw, h = *ih, nw = (w + 1) / 2, nh = (h + 1) / 2;
    const uint32_t m = 0x00FF00FFu, half = 0x00020002u;
    uint32_t* d = p;
    for (unsigned y = 0; y < nh; y++) {
        const uint32_t* a = p + (size_t)(2 * y) * w, *b = 2 * y + 1 < h ? a + w : a;
        for (unsigned x = 0; x < w / 2; x++, a += 2, b += 2) {
            const uint32_t s = a[0], t = a[1], u = b[0], v = b[1];
            if (s == t && t == u && u == v) { *d++ = s; continue; }
            const uint32_t e = ((s & m) + (t & m) + (u & m) + (v & m) + half) >> 2 & m;
            const uint32_t o = ((s >> 8 & m) + (t >> 8 & m) + (u >> 8 & m) + (v >> 8 & m) + half) >> 2 & m;
            *d++ = e | o << 8;
        }
        if (w & 1) {
            const uint32_t s = a[0], u = b[0];
            const uint32_t e = (2 * (s & m) + 2 * (u & m) + half) >> 2 & m, o = (2 * (s >> 8 & m) + 2 * (u >> 8 & m) + half) >> 2 & m;
            *d++ = e | o << 8;
        }
    }
    *iw = nw; *ih = nh;
}
/* the rounding of 16-bit formats as tables (tf_put64), NULL: the format holds all bits */
static const uint16_t (*tf_tab(unsigned fmt))[256]
{
    static const uint8_t bits[WII_PICA_TEX_FORMATS][4][2] = {                       /* bits, where they go */
        [WII_PICA_TEX_RGBA5551] = {{5, 11}, {5, 6}, {5, 1}, {1, 0}}, [WII_PICA_TEX_RGB565] = {{5, 11}, {6, 5}, {5, 0}, {0, 0}}, [WII_PICA_TEX_RGBA4] = {{4, 12}, {4, 8}, {4, 4}, {4, 0}},
        [WII_PICA_TEX_LA4] = {{4, 4}, {0, 0}, {0, 0}, {4, 0}}, [WII_PICA_TEX_L4] = {{4, 0}, {0, 0}, {0, 0}, {0, 0}}};
    static uint16_t tab[WII_PICA_TEX_FORMATS][4][256]; static uint8_t made[WII_PICA_TEX_FORMATS];
    const int cut = bits[fmt][0][0] != 0;
    if (cut && !made[fmt]) {
        for (int c = 0; c < 4; c++) for (unsigned v = 0; v < 256; v++) tab[fmt][c][v] = (uint16_t)(((v * ((1u << bits[fmt][c][0]) - 1) + 127) / 255) << bits[fmt][c][1]);
        made[fmt] = 1;
    }
    return cut ? (const uint16_t (*)[256])tab[fmt] : NULL;
}
static void wii_gx_tile_mips_fast(uint8_t* lin, unsigned iw, unsigned ih, uint8_t* tiled, unsigned w, unsigned h, unsigned fmt, unsigned levels)
{
    const uint16_t (*const t)[256] = tf_tab(fmt);
    uint32_t* const p = (uint32_t*)(void*)lin;
    for (unsigned k = 0; k < levels; k++) {
        tiled += wii_gx_pica_bytes(fmt, w, h);
        tf_halve(p, &iw, &ih);
        w >>= 1; h >>= 1;
        tf_tile(p, iw, ih, tiled, w, h, fmt, t);
    }
}
#endif
