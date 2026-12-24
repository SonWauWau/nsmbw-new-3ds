/* test_wii_gx_texfast.c - wii_gx_texfast.h gives the same bytes as wii_gx.c's plain functions: every format, sizes that are no whole blocks, contents of every
 * class (grey, few bits, one bit of alpha, noise, areas of one colour). Host: gcc test_wii_gx_texfast.c wii_gx.c -lm */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "wii_gx.h"
#include "wii_gx_texfast.h"
static unsigned rs = 1;
static unsigned rnd(void) { rs = rs * 1664525u + 1013904223u; return rs >> 8; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
static unsigned pot(unsigned v) { unsigned p = 8; while (p < v) p <<= 1; return p; }
int main(void)
{
    static const uint8_t F[] = {0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 14};
    unsigned long checks = 0, fails = 0; unsigned seen[WII_PICA_TEX_FORMATS] = {0};
    uint8_t* src = malloc(1 << 22), *a = malloc((1 << 22) + 64), *b = malloc((1 << 22) + 64), *ta = malloc(1 << 23), *tb = malloc(1 << 23);
    static uint8_t pal[16384][4];
    double slow = 0, fast = 0;
    for (int it = 0; it < 6000; it++) {
        rs = (unsigned)it * 7919u + 1;
        const unsigned fmt = F[(unsigned)it % sizeof F], big = it % 40 == 0;
        const unsigned w = big ? 1 + rnd() % 400 : rnd() % 3 ? 8u << rnd() % 5 : 1 + rnd() % 130, h = big ? 1 + rnd() % 400 : rnd() % 3 ? 8u << rnd() % 5 : 1 + rnd() % 130;
        const size_t n = wii_gx_texture_bytes(fmt, w, h);
        const unsigned kind = rnd() % 6;
        for (size_t i = 0; i < n; i++) src[i] = (uint8_t)(kind == 0 ? 0 : kind == 1 ? (i >> 6) * 37 : kind == 2 ? (rnd() & 1 ? 255 : 0) : rnd());
        if (fmt == 5 && kind >= 3) for (size_t i = 0; i < n; i += 2) { if (kind == 3) src[i] |= 0x80; else if (kind == 4) { if (rnd() & 1) src[i] |= 0x80; else src[i] = src[i + 1] = 0; } }
        if ((fmt == 4 || fmt == 14) && kind == 3) for (size_t i = 0; i + 1 < n; i += 2) { const unsigned g = rnd() & 31, v = g << 11 | (g << 1 | g >> 4) << 5 | g; src[i] = (uint8_t)(v >> 8); src[i + 1] = (uint8_t)v; }
        const unsigned pf = rnd() % 3, mask = rnd() % 4;
        for (unsigned i = 0; i < 16384; i++) { uint16_t v = (uint16_t)rnd(); if (mask == 1) v |= 0x8000; if (mask == 2) v = (uint16_t)((v & 1) * 0xFFFF); wii_gx_pal_entry(v, pf, pal[i]); }
        memset(a, 0xEE, 4u * w * h + 64); memset(b, 0xEE, 4u * w * h + 64);
        const int ra = wii_gx_decode_texture(src, fmt, w, h, (const uint8_t (*)[4])pal, a), rb = wii_gx_decode_fast(src, fmt, w, h, (const uint8_t (*)[4])pal, b);
        checks++; if (ra != rb || memcmp(a, b, 4u * w * h + 64)) { if (fails++ < 10) printf("FAIL: decode format %u %ux%u kind %u\n", fmt, w, h, kind); continue; }
        if (it % 3 == 0) {                                  /* any class of contents, whatever the GX format could hold */
            const unsigned c = rnd() % 9;
            for (size_t i = 0; i < (size_t)w * h; i++) {
                const unsigned r = rnd(), g = r >> 8; uint8_t* t = a + 4 * i;
                #define X4(v) (uint8_t)(((v) & 15) * 17)
                #define X5(v) (uint8_t)(((v) & 31) << 3 | ((v) & 31) >> 2)
                switch (c) {
                case 0: t[0] = t[1] = t[2] = X4(r); t[3] = 255; break;
                case 1: t[0] = t[1] = t[2] = X4(r); t[3] = X4(g); break;
                case 2: t[0] = t[1] = t[2] = (uint8_t)r; t[3] = 255; break;
                case 3: t[0] = t[1] = t[2] = (uint8_t)r; t[3] = (uint8_t)g; break;
                case 4: t[0] = X5(r); t[1] = (uint8_t)((g & 63) << 2 | (g & 63) >> 4); t[2] = X5(r >> 5); t[3] = 255; break;
                case 5: t[0] = X5(r); t[1] = X5(g); t[2] = X5(r >> 5); t[3] = r & 0x4000 ? 255 : 0; break;
                case 6: t[0] = X4(r); t[1] = X4(g); t[2] = X4(r >> 4); t[3] = X4(r >> 12); break;
                case 7: t[0] = (uint8_t)r; t[1] = (uint8_t)g; t[2] = (uint8_t)(r >> 16); t[3] = 255; break;
                default: if (i + 1 == (size_t)w * h) t[rnd() & 3] ^= 1; break;      /* one bit in the very last texel */
                }
            }
            memcpy(b, a, 4u * w * h);
        }
        uint8_t va[4], vb[4];
        const unsigned p = wii_gx_pick_format(a, (size_t)w * h, va), q = wii_gx_pick_fast(b, (size_t)w * h, vb);
        checks++; if (p != q || memcmp(va, vb, 4)) { if (fails++ < 10) printf("FAIL: pick format %u %ux%u kind %u: %u / %u, mean %02X%02X%02X%02X / %02X%02X%02X%02X\n", fmt, w, h, kind, p, q, va[0], va[1], va[2], va[3], vb[0], vb[1], vb[2], vb[3]); }
        seen[p]++;
        const unsigned tw = pot(w), th = pot(h), lv = wii_gx_mip_levels(tw, th); const size_t tb_n = wii_gx_mip_bytes(p, tw, th, lv);
        for (unsigned o = 0; o < 2; o++) {                                              /* the format picked, and any other it could be stored in */
            const unsigned f = o ? (unsigned[]){WII_PICA_TEX_RGBA8, WII_PICA_TEX_RGB8, WII_PICA_TEX_LA8, WII_PICA_TEX_RGBA4}[rnd() % 4] : p; const size_t m = o ? wii_gx_mip_bytes(f, tw, th, lv) : tb_n;
            uint8_t *la = malloc(4u * w * h + 64), *lb = malloc(4u * w * h + 64); memcpy(la, a, 4u * w * h); memcpy(lb, a, 4u * w * h);
            memset(ta, 0xCC, m + 64); memset(tb, 0xCC, m + 64);
            wii_gx_tile(la, w, h, ta, tw, th, f); if (lv) wii_gx_tile_mips(la, w, h, ta, tw, th, f, lv);
            wii_gx_tile_fast(lb, w, h, tb, tw, th, f); if (lv) wii_gx_tile_mips_fast(lb, w, h, tb, tw, th, f, lv);
            checks++; if (memcmp(ta, tb, m + 64)) { size_t i = 0; while (ta[i] == tb[i]) i++; if (fails++ < 10) printf("FAIL: tile to %u, %ux%u in %ux%u, %u levels: byte %zu of %zu\n", f, w, h, tw, th, lv, i, m); }
            free(la); free(lb);
        }
    }
    printf("formats stored:"); for (unsigned i = 0; i < WII_PICA_TEX_FORMATS; i++) if (seen[i]) printf(" %u: %u", i, seen[i]);
    printf("\n");
    { static const uint8_t F2[] = {WII_PICA_TEX_RGBA8, WII_PICA_TEX_RGB8, WII_PICA_TEX_RGBA5551, WII_PICA_TEX_RGB565, WII_PICA_TEX_RGBA4, WII_PICA_TEX_LA8, WII_PICA_TEX_L8, WII_PICA_TEX_LA4, WII_PICA_TEX_L4};
      for (unsigned i = 0; i < sizeof F2; i++) { checks++; if (seen[F2[i]] < 20) { fails++; printf("FAIL: format %u stored only %u times: the test does not cover it\n", F2[i], seen[F2[i]]); } } }
    for (unsigned k = 0; k < sizeof F; k++) {                                               /* times: 256 x 256, x86 */
        rs = k; for (size_t i = 0; i < 1 << 18; i++) src[i] = (uint8_t)rnd();
        double t0 = now(); uint8_t v[4];
        for (int r = 0; r < 20; r++) { wii_gx_decode_texture(src, F[k], 256, 256, (const uint8_t (*)[4])pal, a); const unsigned f = wii_gx_pick_format(a, 65536, v); wii_gx_tile(a, 256, 256, ta, 256, 256, f); wii_gx_tile_mips(a, 256, 256, ta, 256, 256, f, 3); }
        double t1 = now();
        for (int r = 0; r < 20; r++) { wii_gx_decode_fast(src, F[k], 256, 256, (const uint8_t (*)[4])pal, a); const unsigned f = wii_gx_pick_fast(a, 65536, v); wii_gx_tile_fast(a, 256, 256, ta, 256, 256, f); wii_gx_tile_mips_fast(a, 256, 256, ta, 256, 256, f, 3); }
        const double t2 = now(); slow += t1 - t0; fast += t2 - t1;
        printf("  GX format %2u, 256 x 256: %.2f -> %.2f ms (x86)\n", F[k], (t1 - t0) / 20, (t2 - t1) / 20);
    }
    printf("gx_texfast: %lu checks, %lu failed; %.1f times as fast here\n", checks, fails, slow / fast);
    free(src); free(a); free(b); free(ta); free(tb);
    return fails != 0;
}
