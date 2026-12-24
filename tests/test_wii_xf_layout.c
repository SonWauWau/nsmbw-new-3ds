/* test_wii_xf_layout.c - wii_xf_layout.c: every layout feeds the shader the same input values as L0 (the arrays'
 * components and the fixed values), stays inside wii_xf_layout_bytes, keeps buffers aligned, uses no fixed
 * attribute in L1-L3 and one buffer in L3. Random inputs (formats, component counts, strides, fixed values). */
#include "wii_xf_layout.h"
#include "wii_pica_vsh.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { if (g_fail < 12) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } g_fail++; } } while (0)
static uint32_t g_rng = 12345;
static uint32_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 17; g_rng ^= g_rng << 5; return g_rng; }

int main(void)
{
    enum { GUARD = 64 };
    static const float odd[4] = {77.25f, -3.5f, 12345.0f, 9.75f};
    unsigned long long checked = 0, by_layout[WII_XF_LAYOUTS] = {0};
    for (int sc = 0; sc < 3000; sc++) {
        WiiGxXf x;
        memset(&x, 0, sizeof x);
        const unsigned nv = 1 + rnd() % (rnd() % 8 ? 40 : 3000);
        unsigned off = 0;
        for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
            WiiGxXfInput* in = &x.in[i];
            if (i == WII_GX_XF_POS || rnd() % 2) {
                in->fmt = (uint8_t)(rnd() % 4); in->cnt = (uint8_t)(1 + rnd() % 4);
                const unsigned cs = in->fmt == WII_GX_XF_FLOAT ? 4 : in->fmt == WII_GX_XF_SHORT ? 2 : 1;
                in->stride = (uint8_t)((cs * in->cnt + 3) / 4 * 4);     /* as wii_gx.c xf_array */
                in->off = off; off += (in->stride * nv + 15u) & ~15u;
            } else {
                for (int c = 0; c < 4; c++)
                    in->fixed[c] = rnd() % 3 ? (float)(rnd() % 256) : (rnd() % 2 ? -(float)(rnd() % 100) - 0.5f : (float)(rnd() % 70000) / 7.0f);
            }
        }
        uint8_t* data = malloc(off + 16);
        for (unsigned k = 0; k < off; k++) data[k] = (uint8_t)rnd();
        for (int i = 0; i < WII_GX_XF_INPUTS; i++)       /* floats: finite values (NaN != NaN would fail the compare) */
            if (x.in[i].cnt && x.in[i].fmt == WII_GX_XF_FLOAT)
                for (unsigned v = 0; v < nv; v++)
                    for (unsigned c = 0; c < x.in[i].cnt; c++) { const float f = (float)((int)(rnd() % 20001) - 10000) / 8.0f; memcpy(data + x.in[i].off + v * x.in[i].stride + 4 * c, &f, 4); }
        /* reference: L0 with the 0, 0, 0, 1 fill */
        WiiXfLayout l0;
        wii_xf_layout_build(&x, data, nv, 0, NULL, &l0);
        CHECK(wii_xf_layout_bytes(&x, nv, 0) == 0, "L0 needs bytes");
        CHECK(!wii_xf_layout_hw_bad(&l0), "L0 breaks the stride rule");
        /* L0 against the arrays themselves (the reference of the others must be right on its own) */
        for (unsigned v = 0; v < nv; v++) {
            float in[WII_GX_XF_INPUTS][4];
            wii_xf_layout_load(&l0, v, NULL, in);
            for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
                float want[4];
                memcpy(want, x.in[i].fixed, sizeof want);
                if (x.in[i].cnt) pica_load_attr(data + x.in[i].off + v * x.in[i].stride, x.in[i].fmt, x.in[i].cnt, want);
                CHECK(!memcmp(in[i], want, 4 * (x.in[i].cnt ? x.in[i].cnt : 4)), "L0 vertex %u input %d", v, i);
            }
        }
        float (*ref)[WII_GX_XF_INPUTS][4] = malloc(nv * sizeof *ref);
        for (unsigned v = 0; v < nv; v++) wii_xf_layout_load(&l0, v, NULL, ref[v]);
        for (int lay = 1; lay < WII_XF_LAYOUTS; lay++) {
            const unsigned bytes = wii_xf_layout_bytes(&x, nv, lay);
            uint8_t* raw = malloc(bytes + 16 + GUARD);
            uint8_t* out = (uint8_t*)(((uintptr_t)raw + 15) & ~(uintptr_t)15);
            memset(out + bytes, 0xA5, GUARD);
            WiiXfLayout l;
            wii_xf_layout_build(&x, data, nv, lay, out, &l);
            CHECK(!wii_xf_layout_hw_bad(&l), "L%d breaks the stride rule", lay);
            int guard = 1;
            for (int k = 0; k < GUARD; k++) guard &= out[bytes + k] == 0xA5;
            CHECK(guard, "L%d wrote past wii_xf_layout_bytes (%u)", lay, bytes);
            for (int k = 0; k < l.nattr; k++) CHECK(l.cnt[k] != 0, "L%d has a fixed attribute (%d)", lay, k);
            if (lay == 3) CHECK(l.nbuf == 1 && l.buf[0].n == WII_GX_XF_INPUTS, "L3: %d buffers", l.nbuf);
            int regs = 0;
            for (int k = 0; k < l.nattr; k++) regs |= 1 << l.reg[k];
            CHECK(regs == (1 << WII_GX_XF_INPUTS) - 1, "L%d: inputs not each fed once (%x)", lay, regs);
            for (int b = 0; b < l.nbuf; b++) {
                const WiiXfBuf* B = &l.buf[b];
                const int own = B->p >= out && B->p < out + bytes + 1;
                CHECK(B->stride && B->stride % 4 == 0 && B->stride < 256, "L%d buffer %d stride %u", lay, b, B->stride);
                if (own) CHECK(((uintptr_t)B->p & 15) == 0, "L%d buffer %d not 16-byte aligned", lay, b);
            }
            for (int pass = 0; pass < 2; pass++) {       /* the values must not depend on the loader's fill */
                for (unsigned v = 0; v < nv; v++) {
                    float in[WII_GX_XF_INPUTS][4];
                    for (int i = 0; i < WII_GX_XF_INPUTS; i++) for (int c = 0; c < 4; c++) in[i][c] = NAN;
                    wii_xf_layout_load(&l, v, pass ? odd : NULL, in);
                    for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
                        const unsigned n = x.in[i].cnt ? x.in[i].cnt : 4;
                        for (unsigned c = 0; c < n; c++)
                            CHECK(in[i][c] == ref[v][i][c], "L%d vertex %u input %d comp %u: %g, L0 %g (fmt %u cnt %u)", lay, v, i, c,
                                  (double)in[i][c], (double)ref[v][i][c], x.in[i].fmt, x.in[i].cnt);
                    }
                    checked++;
                }
            }
            by_layout[lay]++;
            free(raw);
        }
        free(ref); free(data);
    }
    {   /* the check itself: each broken rule is seen */
        static const uint8_t mem[64] __attribute__((aligned(16)));
        WiiXfLayout l;
        memset(&l, 0, sizeof l);
        l.nattr = 1; l.nbuf = 1; l.fmt[0] = WII_GX_XF_SHORT; l.cnt[0] = 4; l.buf[0].p = mem; l.buf[0].stride = 8; l.buf[0].n = 1;
        CHECK(!wii_xf_layout_hw_bad(&l), "short4 in 8 bytes is fine");
        l.cnt[0] = 3; CHECK(wii_xf_layout_hw_bad(&l), "short3 in 8 bytes not seen"); l.cnt[0] = 4;
        l.buf[0].stride = 0; CHECK(wii_xf_layout_hw_bad(&l), "stride 0 not seen"); l.buf[0].stride = 8;
        l.buf[0].p = mem + 1; CHECK(wii_xf_layout_hw_bad(&l), "odd address not seen"); l.buf[0].p = mem;
        l.nbuf = 0; CHECK(wii_xf_layout_hw_bad(&l), "no buffer at all not seen");
    }
    printf("wii_xf_layout: 3000 scenarios, %llu vertex loads compared (L1 %llu, L2 %llu, L3 %llu scenarios)\n", checked,
           by_layout[1], by_layout[2], by_layout[3]);
    printf(g_fail ? "wii_xf_layout: %d FAILED\n" : "wii_xf_layout: all checks passed\n", g_fail);
    return g_fail != 0;
}
