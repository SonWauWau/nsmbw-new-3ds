/* test_gx_direct.c - gx_direct.c (3DS: GPU commands of a GPU-transform draw without citro3d).
 * 1. Random draws one after another (only differences are written): after every draw the register file of gxd_parse must equal
 *    the one after writing the same draw with nothing known, and the values computed here from the register descriptions.
 * 2. The list is well formed, never longer than GXD_MAX_WORDS, exactly one draw each, no words for nothing changed.
 * 3. The shader's short paths (wii_xf_fold.h) in between: their vectors and bools are there, matrix rows are only sent when a
 *    draw reads them and none is ever lost; the depth test is turned with the depth (gx_zrange.h).
 * What it does NOT check: that these are the values citro3d writes (--gx-direct-check does, in Azahar / on the 3DS).
 * gcc -std=gnu11 -I. -I3ds/launcher/source test_gx_direct.c 3ds/launcher/source/gx_direct.c wii_gx.c wii_xf_layout.c wii_xf_fold.c -lm */
#include "gx_direct.h"
#include "gx_zrange.h"
#include "gx_scissor.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned long fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (fails++ < 20) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static uint32_t rs = 1;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static unsigned R(unsigned n) { return rnd() % n; }
static float rf(void) { return (float)((int)R(20001) - 10000) / 64.0f; }
static uint32_t fu(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float xfm[WII_GX_XF_ROWS * 4], mir[96][4];
static WiiPicaState st; static WiiGxXf x; static GxdTex tex[3];
static void rnd_state(void)
{
    st.nstages = 1 + (int)R(6);
    for (int i = 0; i < 6; i++) { uint8_t* p = (uint8_t*)&st.st[i]; for (unsigned k = 0; k < sizeof st.st[i]; k++) p[k] = (uint8_t)R(16);
        st.st[i].scale_rgb = (uint8_t)R(3); st.st[i].scale_a = (uint8_t)R(3); for (int k = 0; k < 4; k++) st.st[i].konst[k] = (uint8_t)rnd(); }
    st.buf_upd_rgb = (uint8_t)R(16); st.buf_upd_a = (uint8_t)R(16); for (int k = 0; k < 4; k++) st.buf_color[k] = (uint8_t)rnd();
    st.blend_on = (uint8_t)R(2); st.blend_eq = (uint8_t)R(3); st.blend_src = (uint8_t)R(15); st.blend_dst = (uint8_t)R(15);
    st.atest_on = (uint8_t)R(2); st.atest_func = (uint8_t)R(8); st.atest_ref = (uint8_t)rnd();
    st.ztest_on = (uint8_t)R(2); st.zfunc = (uint8_t)R(8); st.zwrite = (uint8_t)R(2); st.write_rgb = (uint8_t)R(2); st.write_a = (uint8_t)R(2); st.cull = (uint8_t)R(3);
}
static void rnd_inputs(void)
{
    static const uint8_t fsz[4] = {1, 1, 2, 4};
    unsigned off = 0;
    for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
        WiiGxXfInput* in = &x.in[i];
        memset(in, 0, sizeof *in);
        for (int c = 0; c < 4; c++) in->fixed[c] = R(4) ? rf() : (float)R(2);
        if (i == 0 || R(2)) { in->fmt = (uint8_t)R(4); in->cnt = (uint8_t)(1 + R(4)); in->stride = (uint8_t)((fsz[in->fmt] * in->cnt + 3) & ~3); in->off = off; off += 16 * (1 + R(9)); }
    }
}
static void rnd_uniforms(void)
{
    float* f = x.view_clip[0]; const size_t n = (size_t)((float*)(void*)x.u_on - f);
    for (size_t i = 0; i < n; i++) if (!R(3)) f[i] = rf();
    for (int u = 0; u < 3; u++) { x.u_on[u] = (uint8_t)R(2); x.u_stq[u] = (uint8_t)R(2); x.u_dual[u] = (uint8_t)R(2); x.u_norm[u] = (uint8_t)R(2); }
}
int main(void)
{
    /* float24: exact for the values it can hold */
    for (int i = 0; i < 100000; i++) {
        const int e = (int)R(126) - 62; const uint32_t m = rnd() & 0xFFFF, s = R(2);
        uint32_t u = s << 31 | (uint32_t)(e + 127) << 23 | m << 7; float f; memcpy(&f, &u, 4);
        CHECK(gxd_f24(f) == (s << 23 | (uint32_t)(e + 63) << 16 | m), "f24 %a -> %06X", f, gxd_f24(f));
    }
    CHECK(gxd_f24(0.0f) == 0 && gxd_f24(1.0f) == 0x3F0000 && gxd_f24(-2.0f) == 0xC00000, "f24 of 0, 1, -2: %X %X %X", gxd_f24(0.0f), gxd_f24(1.0f), gxd_f24(-2.0f));
    WiiGxXfLoc loc; int r = 66, b = 0;           /* the shader's layout: xfm at c0, the others behind it */
    memset(&loc, 0, sizeof loc);
    loc.xfm = 0; loc.proj = r; r += 4; loc.pscale = r++; loc.csel = r++; loc.cmat = r++; loc.casel = r++; loc.cacst = r++;
    loc.b_xf = b++;
    for (int u = 0; u < 3; u++) { loc.us[u] = r++; loc.uo[u] = r++; if (u < 2) { loc.up[u] = r; r += 3; } loc.uk[u] = r++; }
    loc.up[2] = r; r += 3;
    loc.b_fast = b++; loc.b_skin = b++;
    for (int u = 0; u < 3; u++) { loc.b_on[u] = b++; loc.b_stq[u] = b++; loc.b_dual[u] = b++; loc.b_norm[u] = b++; }
    CHECK(r <= 96 && b <= 16, "uniform layout %d %d", r, b);
    static GxDirect d; static GxdRegs inc, full; static uint32_t cmd[8 * GXD_MAX_WORDS]; static uint8_t vdata[65536], raw[65536 * 4] __attribute__((aligned(16)));
    float efb[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}, clip[4][4];
    unsigned long long kinds[4] = {0}, late = 0; uint32_t owed[3] = {0, 0, 0};      /* rows written and not yet read by any draw */
    x.xfm = xfm;
    memset(&st, 0, sizeof st); rnd_state(); rnd_inputs(); rnd_uniforms();
    for (int u = 0; u < 3; u++) for (int k = 0; k < 5; k++) tex[u].r[k] = rnd();
    unsigned long long words = 0; unsigned most = 0, quiet = 0;
    for (int n = 0; n < 60000; n++) {
        const unsigned what = R(64) ? rnd() : 0;
        int newst = 0;
        if (what & 1) { rnd_state(); newst = 1; }
        if (what & 2) { const int u = (int)R(3); for (int k = 0; k < 5; k++) tex[u].r[k] = rnd(); tex[u].type = R(14); st.tex[u].tex = (const WiiGxTex*)(uintptr_t)(8 + 8 * (size_t)R(1000)); newst = 1; }
        if (what & 4) rnd_inputs();
        if (what & 8) rnd_uniforms();
        if ((what & 0x700) == 0x700) for (int i = 0; i < 16; i++) efb[i / 4][i % 4] = rf();
        memset(x.rows_dirty, 0, sizeof x.rows_dirty);
        const int nrows = what & 16 ? (int)R(8) : what & 0x20 && !R(20) ? 66 : 0;
        for (int i = 0; i < nrows; i++) { const unsigned q = nrows == 66 ? (unsigned)i : R(66); x.rows_dirty[q >> 5] |= 1u << (q & 31); for (int c = 0; c < 4; c++) xfm[4 * q + c] = rf(); }
        const unsigned nv = 3 + R(40), ni = 3 * (1 + R(50));
        const uint32_t idx_off = 2 * R(1 << 20);
        for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++) { double v = 0; for (int j = 0; j < 4; j++) v += (double)efb[i][j] * x.view_clip[j][k]; clip[i][k] = (float)v; }
        /* a short path: any vectors will do (what wii_xf_fold computes has its own test) */
        static WiiXfFold fv;
        const int kind = n % 512 < 256 ? (int)R(4) : n & 1024 ? WII_XF_FAST : WII_XF_GENERAL;      /* mixed, and long rows of one */
        fv.kind = kind; fv.n = kind == WII_XF_FAST ? 12 : 15; fv.norm = kind == WII_XF_FAST ? 0 : R(8);
        for (unsigned i = 0; i < fv.n; i++) if (!R(3)) for (int k = 0; k < 4; k++) fv.c[i][k] = rf();
        const WiiXfFold* const fold = kind != WII_XF_GENERAL ? &fv : NULL;
        kinds[kind]++;
        const int L = fold ? 0 : (int)R(4);
        WiiXfLayout lay; uint32_t off[WII_GX_XF_INPUTS];
        if (fold) wii_xf_layout_fold(&x, vdata, kind, fv.norm, &lay); else wii_xf_layout_build(&x, vdata, nv, L, raw, &lay);
        if (!R(300)) { d.zmode ^= GX_Z_REV; gxd_reset(&d); }       /* only while nothing is known: gx_citro.c sets it in direct_enter */
        for (int i = 0; i < lay.nbuf; i++) off[i] = 16 * R(1 << 20);
        if (!R(200)) gxd_reset(&d);              /* citro3d was used: its uniforms were handed over, the registers are unknown */
        const int same = !newst && gxd_same_state(&d, &st);
        if (newst && d.known && !(what & 2)) CHECK(!gxd_same_state(&d, &st) || !memcmp(&d.st, &st, sizeof st), "same state");
        GxDirect f = d; gxd_reset(&f);           /* the same draw with nothing known */
        uint32_t* e = gxd_draw(&d, cmd, same ? NULL : &st, same ? NULL : tex, &x, &loc, (const float (*)[4])clip, fold, &lay, off, idx_off, ni);
        const unsigned w = (unsigned)(e - cmd);
        words += w; if (w > most) most = w;
        CHECK(w <= GXD_MAX_WORDS && !(w & 1), "%u words", w);
        const uint64_t before = inc.draws;
        CHECK(gxd_parse(&inc, cmd, e, NULL, NULL) == 0, "malformed list");
        CHECK(inc.draws == before + 1, "draws %llu", (unsigned long long)(inc.draws - before));
        e = gxd_draw(&f, cmd, &st, tex, &x, &loc, (const float (*)[4])clip, fold, &lay, off, idx_off, ni);
        CHECK(gxd_parse(&full, cmd, e, NULL, NULL) == 0 && e - cmd <= (long)GXD_MAX_WORDS, "malformed full list");
        if (memcmp(inc.reg, full.reg, sizeof inc.reg)) { unsigned q = 0; while (inc.reg[q] == full.reg[q]) q++; CHECK(0, "draw %d: register 0x%03X is %08X, written in full %08X", n, q, inc.reg[q], full.reg[q]); }
        CHECK(!memcmp(inc.unif, full.unif, sizeof inc.unif), "draw %d: uniforms", n);
        for (int k = 0; k < lay.nattr; k++) if (!lay.cnt[k]) {
            const float* v = lay.fixed[k]; const uint32_t X = gxd_f24(v[0]), Y = gxd_f24(v[1]), Z = gxd_f24(v[2]), W = gxd_f24(v[3]);
            uint8_t by[12]; for (int i = 0; i < 3; i++) { by[i] = (uint8_t)(X >> 8 * i); by[3 + i] = (uint8_t)(Y >> 8 * i); by[6 + i] = (uint8_t)(Z >> 8 * i); by[9 + i] = (uint8_t)(W >> 8 * i); }
            uint32_t want[3]; memcpy(want, by, 12);  /* 12 bytes x, y, z, w, sent last word first */
            CHECK(inc.fix[k][0] == want[2] && inc.fix[k][1] == want[1] && inc.fix[k][2] == want[0], "fixed attribute %d", k);
        }
        /* the uniforms as gx_citro.c's citro3d path computes them */
        for (int i = 0; i < 3; i++) owed[i] |= x.rows_dirty[i];
        const int reads = kind == WII_XF_GENERAL || kind == WII_XF_SKIN;
        if (reads) {
            for (unsigned q = 0; q < 66; q++) if (owed[q >> 5] >> (q & 31) & 1) { memcpy(mir[q], xfm + 4 * q, 16); late += !(x.rows_dirty[q >> 5] >> (q & 31) & 1); }
            memset(owed, 0, sizeof owed);
        }
        static uint16_t bv; 
        if (fold) { memcpy(mir[loc.proj], fv.c, fv.n * 16); bv = wii_xf_fold_bools(&fv, &loc, bv); }
        else wii_gx_xf_uniforms(&x, &loc, (const float (*)[4])efb, mir, &bv);
        for (int q = 0; q < r; q++) for (int c = 0; c < 4; c++) CHECK(inc.unif[q][c] == fu(mir[q][c]), "draw %d (path %d): c%d[%d]", n, kind, q, c);
        CHECK(inc.reg[0x2B0] == (0x7FFF0000u | bv), "bools %08X", inc.reg[0x2B0]);
        CHECK(!memcmp(d.pend, owed, sizeof owed), "draw %d: rows still to be sent", n);
        CHECK((bv >> loc.b_fast & 1) == (fold != NULL), "draw %d: b_fast", n);
        if (kind >= WII_XF_NORMAL) { CHECK(!(bv >> loc.b_xf & 1) && (bv >> loc.b_skin & 1) == (kind == WII_XF_SKIN), "draw %d: bools of path %d", n, kind); for (int u = 0; u < 3; u++) CHECK((bv >> loc.b_norm[u] & 1) == (fv.norm >> u & 1), "b_norm%d", u); }
        else CHECK(bv >> loc.b_xf & 1, "draw %d: b_xf", n);
        CHECK(inc.reg[0x227] == (idx_off | 0x80000000u) && inc.reg[0x228] == ni, "index buffer");
        uint32_t a[2] = {0, 0x0FFF0000}; for (int k = 0; k < lay.nattr; k++) if (lay.cnt[k]) { a[k / 8] |= (uint32_t)(lay.fmt[k] + 4 * (lay.cnt[k] - 1)) << 4 * (k % 8); a[1] &= ~(1u << (16 + k)); }
        CHECK(inc.reg[0x201] == a[0] && inc.reg[0x202] == (a[1] | (uint32_t)(lay.nattr - 1) << 28), "attribute formats");
        for (int k = 0; k < lay.nattr; k++) CHECK((inc.reg[0x2BB] >> 4 * k & 15) == lay.reg[k], "attribute %d goes to v%u", k, inc.reg[0x2BB] >> 4 * k & 15);
        CHECK((inc.reg[0x2B9] & 15) == (uint32_t)(lay.nattr - 1) && inc.reg[0x242] == (uint32_t)(lay.nattr - 1), "number of attributes");
        for (int i = 0; i < 12; i++) {
            const uint32_t n2 = i < lay.nbuf ? lay.buf[i].n : 0;
            CHECK(inc.reg[0x205 + 3 * i] >> 28 == n2, "buffer %d has %u attributes", i, inc.reg[0x205 + 3 * i] >> 28);
            if (n2) CHECK(inc.reg[0x203 + 3 * i] == off[i] && (inc.reg[0x205 + 3 * i] >> 16 & 0xFF) == lay.buf[i].stride, "buffer %d", i);
        }
        {
            static const uint8_t gasf[8] = {2, 0, 0, 0, 3, 3, 2, 2}, turned[8] = {0, 1, 2, 3, 6, 7, 4, 5};
            const unsigned zf = st.ztest_on ? d.zmode & GX_Z_REV ? turned[st.zfunc] : st.zfunc : 1;
            CHECK(inc.reg[0x126] >> 24 == gasf[zf], "gas depth function"); CHECK((inc.reg[0x107] >> 4 & 7) == zf, "depth function %u, GX %u, mode %d", inc.reg[0x107] >> 4 & 7, st.zfunc, d.zmode);
        }
        CHECK(gx_cull_reg(0, 1) == 0 && gx_cull_reg(1, 0) == 2 && gx_cull_reg(1, 1) == 1 && gx_cull_reg(2, 0) == 1 && gx_cull_reg(2, 1) == 2, "gx_cull_reg");
        CHECK(inc.reg[0x40] == (st.cull == 0 ? 0u : (st.cull == WII_PICA_CULL_CW) != d.flip ? 2u : 1u), "cull mode %u, flip %d: %u", st.cull, d.flip, inc.reg[0x40]);
        CHECK(inc.reg[0x104] == ((st.atest_on ? 1u : 0u) | (uint32_t)st.atest_func << 4 | (uint32_t)st.atest_ref << 8), "alpha test");
        for (int u = 0; u < 3; u++) { const unsigned q = u == 0 ? 0x81 : u == 1 ? 0x91 : 0x99; CHECK(!memcmp(&inc.reg[q], tex[u].r, 20), "texture %d", u); }
        /* the same draw again: the draw itself and the fixed attributes only */
        memset(x.rows_dirty, 0, sizeof x.rows_dirty);
        int nfix = 0; for (int k = 0; k < lay.nattr; k++) nfix += !lay.cnt[k];
        const uint64_t cc = inc.cache_clears;
        e = gxd_draw(&d, cmd, NULL, NULL, &x, &loc, (const float (*)[4])clip, fold, &lay, off, idx_off, ni);
        CHECK(e - cmd == 30 + 6 * nfix, "an unchanged draw takes %d words, %d fixed attributes", (int)(e - cmd), nfix);
        quiet += e - cmd == 30 + 6 * nfix;
        gxd_parse(&inc, cmd, e, NULL, NULL);
        CHECK(inc.cache_clears == cc, "texture cache emptied for nothing");
        /* another part of the same draw's indices: a draw and nothing else */
        static GxdRegs was; was = inc;
        e = gxd_again(&d, cmd, idx_off + 48, 24);
        gxd_parse(&inc, cmd, e, NULL, NULL);
        CHECK(e - cmd == 30 && inc.draws == was.draws + 1 && inc.reg[0x227] == ((idx_off + 48) | 0x80000000u) && inc.reg[0x228] == 24, "a second part: %d words, %llu draws", (int)(e - cmd), (unsigned long long)(inc.draws - was.draws));
        was.reg[0x227] = inc.reg[0x227]; was.reg[0x228] = 24;
        CHECK(!memcmp(was.reg, inc.reg, sizeof was.reg) && !memcmp(was.unif, inc.unif, sizeof was.unif) && !memcmp(was.fix, inc.fix, sizeof was.fix), "a second part changes other registers");
    }
    CHECK(kinds[0] > 10000 && kinds[1] > 10000 && kinds[2] > 5000 && kinds[3] > 5000 && late > 10000, "paths %llu %llu %llu %llu, rows sent late %llu", kinds[0], kinds[1], kinds[2], kinds[3], late);
    printf("gx_direct: %lu checks, %lu failures; 60000 random draws (%llu general, %llu / %llu / %llu on the short paths), %.0f words each, at most %u; %u unchanged draws; %llu matrix rows sent later than written\n",
           checks, fails, kinds[0], kinds[1], kinds[2], kinds[3], words / 60000.0, most, quiet, late);
    return fails != 0;
}
