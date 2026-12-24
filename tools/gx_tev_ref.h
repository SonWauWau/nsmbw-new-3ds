/*
 * gx_tev_ref.h - the GX TEV of one pixel exactly as gx_render.py computes it (its raster() stage loop, tev(),
 * ksel()), in double precision: the reference wii_gx_tev_map is checked against (tools/gx_replay --tev-check,
 * test_wii_gx.c). Header only. From memory of the GX hardware like gx_render.py itself; NOT Dolphin-verified.
 *   tex[texmap][texcoord] = the sampled texel of that pair BEFORE the swap table (0..1 RGBA)
 *   ras[chan] = the rasterized color of channel 0 / 1 (0..1 RGBA); out = clip(PREV, 0, 1)
 * Indirect texturing is not modelled here (it changes coordinates, not the combiner).
 */
#ifndef GX_TEV_REF_H
#define GX_TEV_REF_H
#include <stdint.h>
#include <math.h>

static inline int gx_ref_s11(uint32_t x) { x &= 0x7FF; return (x & 0x400) ? (int)x - 0x800 : (int)x; }
static inline double gx_ref_clip(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

/* tev() of gx_render.py on n components (3 = color, 1 = alpha). */
static inline void gx_ref_tev(const double* a, const double* b, const double* c, const double* d, uint32_t env,
                              int n, double* r)
{
    const unsigned bias = (env >> 16) & 3, sub = (env >> 18) & 1, clampf = (env >> 19) & 1, scale = (env >> 20) & 3;
    if (bias == 3) {
        const unsigned mode = (scale << 1) | sub;
        if (n == 3 && (mode == 6 || mode == 7)) {
            for (int k = 0; k < 3; k++) {
                const int m = mode == 6 ? round(a[k] * 255) > round(b[k] * 255) : round(a[k] * 255) == round(b[k] * 255);
                r[k] = d[k] + (m ? c[k] : 0);
            }
        } else {
            const int m = mode % 2 == 0 ? round(a[0] * 255) > round(b[0] * 255) : round(a[0] * 255) == round(b[0] * 255);
            for (int k = 0; k < n; k++) r[k] = d[k] + (m ? c[k] : 0);
        }
    } else {
        static const double bv[4] = {0, 0.5, -0.5, 0}, sv[4] = {1, 2, 4, 0.5};
        for (int k = 0; k < n; k++) {
            const double lerp = a[k] * (1 - c[k]) + b[k] * c[k];
            r[k] = ((sub ? d[k] - lerp : d[k] + lerp) + bv[bias]) * sv[scale];
        }
    }
    for (int k = 0; k < n; k++) r[k] = clampf ? gx_ref_clip(r[k], 0, 1) : gx_ref_clip(r[k], -4, 4);
}

static inline double gx_ref_ksel(unsigned sel, const double kons[4][4], int comp)
{
    static const double fr[8] = {1, 7 / 8.0, 3 / 4.0, 5 / 8.0, 1 / 2.0, 3 / 8.0, 1 / 4.0, 1 / 8.0};
    if (sel < 8) return fr[sel];
    if (comp >= 0 && sel >= 12 && sel <= 15) return kons[sel - 12][comp];
    if (sel >= 16) return kons[(sel - 16) & 3][(sel - 16) >> 2];
    return 0;                                        /* gx_render: unsupported ksel -> 0 */
}

static inline void gx_tev_ref(const uint32_t bp[256], const uint32_t kregs[8], unsigned ntexgen,
                              const double tex[8][8][4], const double ras[2][4], double out[4])
{
    const uint32_t gen = bp[0x00];
    const unsigned ns = ((gen >> 10) & 15) + 1;
    double regs[4][4], kons[4][4];
    for (int i = 0; i < 4; i++) {
        const uint32_t ra = bp[0xE0 + 2 * i], bg = bp[0xE1 + 2 * i];
        regs[i][0] = gx_ref_s11(ra) / 255.0; regs[i][1] = gx_ref_s11(bg >> 12) / 255.0;
        regs[i][2] = gx_ref_s11(bg) / 255.0; regs[i][3] = gx_ref_s11(ra >> 12) / 255.0;
        const uint32_t ka = kregs[2 * i], kb = kregs[2 * i + 1];
        kons[i][0] = (ka & 0xFF) / 255.0; kons[i][1] = ((kb >> 12) & 0xFF) / 255.0;
        kons[i][2] = (kb & 0xFF) / 255.0; kons[i][3] = ((ka >> 12) & 0xFF) / 255.0;
    }
    unsigned swaps[4][4];
    for (int t = 0; t < 4; t++) {
        const uint32_t a = bp[0xF6 + 2 * t], b = bp[0xF7 + 2 * t];
        swaps[t][0] = a & 3; swaps[t][1] = (a >> 2) & 3; swaps[t][2] = b & 3; swaps[t][3] = (b >> 2) & 3;
    }
    for (unsigned s = 0; s < ns; s++) {
        const uint32_t order = bp[0x28 + s / 2] >> (12 * (s & 1));
        const uint32_t ksel = bp[0xF6 + s / 2] >> (10 * (s & 1));
        const uint32_t ce = bp[0xC0 + 2 * s], ae = bp[0xC1 + 2 * s];
        const unsigned texmap = order & 7, texcoord = (order >> 3) & 7, texen = (order >> 6) & 1, chan = (order >> 7) & 7;
        const unsigned kc = (ksel >> 4) & 31, ka = (ksel >> 9) & 31;
        const unsigned* ts = swaps[(ae >> 2) & 3];
        const unsigned* rs = swaps[ae & 3];
        double tx[4] = {0, 0, 0, 0}, rc[4], r0[4] = {0, 0, 0, 0};
        if (texen && texcoord < ntexgen) for (int k = 0; k < 4; k++) tx[k] = tex[texmap][texcoord][ts[k]];
        if (chan == 0 || chan == 1) for (int k = 0; k < 4; k++) r0[k] = ras[chan][k];
        for (int k = 0; k < 4; k++) rc[k] = r0[rs[k]];
        double cin[16][3], ain[8];
        for (int r = 0; r < 4; r++)
            for (int k = 0; k < 3; k++) { cin[2 * r][k] = regs[r][k]; cin[2 * r + 1][k] = regs[r][3]; }
        for (int k = 0; k < 3; k++) {
            cin[8][k] = tx[k]; cin[9][k] = tx[3]; cin[10][k] = rc[k]; cin[11][k] = rc[3];
            cin[12][k] = 1; cin[13][k] = 0.5; cin[14][k] = gx_ref_ksel(kc, kons, k); cin[15][k] = 0;
        }
        for (int r = 0; r < 4; r++) ain[r] = regs[r][3];
        ain[4] = tx[3]; ain[5] = rc[3]; ain[6] = gx_ref_ksel(ka, kons, -1); ain[7] = 0;
        double col[3], alp;
        gx_ref_tev(cin[(ce >> 12) & 15], cin[(ce >> 8) & 15], cin[(ce >> 4) & 15], cin[ce & 15], ce, 3, col);
        gx_ref_tev(&ain[(ae >> 13) & 7], &ain[(ae >> 10) & 7], &ain[(ae >> 7) & 7], &ain[(ae >> 4) & 7], ae, 1, &alp);
        for (int k = 0; k < 3; k++) regs[(ce >> 22) & 3][k] = col[k];
        regs[(ae >> 22) & 3][3] = alp;
    }
    /* output = the last stage's destination registers (Dolphin: "regardless of the used destination register") */
    const uint32_t lc = bp[0xC0 + 2 * (ns - 1)], la = bp[0xC1 + 2 * (ns - 1)];
    for (int k = 0; k < 3; k++) out[k] = gx_ref_clip(regs[(lc >> 22) & 3][k], 0, 1);
    out[3] = gx_ref_clip(regs[(la >> 22) & 3][3], 0, 1);
}
#endif
