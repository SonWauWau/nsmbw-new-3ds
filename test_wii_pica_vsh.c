/* test_wii_pica_vsh.c - the host PICA vertex shader model (wii_pica_vsh.c) on small picasso-built shaders
 * (tests_pica/ *.v.pica, assembled by test_wii_pica_vsh.sh) against results computed by hand from Azahar's rules
 * (wii_pica_vsh.h): arithmetic, MAD operand order, DP3/DP4, MAX/MIN with NaN, FLR, SLT/SGE, RCP/RSQ of one
 * component, inf * 0 = 0 (but NaN * 1 = NaN), MOVA truncation, relative addressing (also past c95: ones),
 * swizzle + negate, IFU/ELSE, JMPU, LOOP with aL, CALL; the attribute loader's formats and defaults.
 *   test_wii_pica_vsh DIR   (DIR holds arith.shbin, special.shbin, flow.shbin) */
#include "wii_pica_vsh.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int fails, oks;
static void check(int c, const char* what) { if (c) oks++; else { fails++; printf("FAIL: %s\n", what); } }

static int same(float a, float b) { return (isnan(a) && isnan(b)) || a == b; }
static void expect4(const float got[4], float x, float y, float z, float w, const char* what)
{
    const float want[4] = { x, y, z, w };
    int ok = 1;
    for (int k = 0; k < 4; k++) ok &= same(got[k], want[k]);
    if (!ok) printf("  %s: got %g %g %g %g, want %g %g %g %g\n", what, got[0], got[1], got[2], got[3], x, y, z, w);
    check(ok, what);
}

static PicaShbin g_s;
static PicaVshUniforms g_u;
static int load(const char* dir, const char* name)
{
    char path[512], err[200];
    snprintf(path, sizeof path, "%s/%s.shbin", dir, name);
    if (pica_shbin_load(&g_s, path, 0, err, sizeof err)) { printf("FAIL: %s: %s\n", path, err); fails++; return 0; }
    memset(&g_u, 0, sizeof g_u);
    pica_vsh_apply_consts(&g_s, &g_u);
    return 1;
}
static void setf(const char* name, int row, float x, float y, float z, float w)
{
    int idx, n;
    if (pica_shbin_uniform(&g_s, name, &idx, &n) != 'f' || row >= n) { printf("FAIL: no float uniform %s[%d]\n", name, row); fails++; return; }
    g_u.f[idx + row][0] = x; g_u.f[idx + row][1] = y; g_u.f[idx + row][2] = z; g_u.f[idx + row][3] = w;
}
static void setb(const char* name, int on)
{
    int idx, n;
    if (pica_shbin_uniform(&g_s, name, &idx, &n) != 'b') { printf("FAIL: no bool uniform %s\n", name); fails++; return; }
    if (on) g_u.b |= (uint16_t)(1u << idx); else g_u.b &= (uint16_t)~(1u << idx);
}
static void seti(const char* name, int x, int y, int z)
{
    int idx, n;
    if (pica_shbin_uniform(&g_s, name, &idx, &n) != 'i') { printf("FAIL: no int uniform %s\n", name); fails++; return; }
    g_u.i[idx][0] = (uint8_t)x; g_u.i[idx][1] = (uint8_t)y; g_u.i[idx][2] = (uint8_t)z; g_u.i[idx][3] = 0;
}
/* output register of declaration n (picasso: o0, o1, ... in .out order) */
static float g_out[16][4];
static const float* out(unsigned n)
{
    for (unsigned i = 0; i < g_s.nout; i++) if (i == n) return g_out[g_s.out[i].reg];
    static float none[4] = { -999, -999, -999, -999 };
    return none;
}
static int run(const float v0[4])
{
    float in[16][4]; char err[200];
    memset(in, 0, sizeof in); memset(g_out, 0, sizeof g_out);
    if (v0) memcpy(in[0], v0, sizeof in[0]);
    PicaVshStats st = { 0, 0 };
    const int r = pica_vsh_run(&g_s, &g_u, (const float (*)[4])in, g_out, &st, err, sizeof err);
    if (r) { printf("FAIL: run: %s\n", err); fails++; }
    return r == 0;
}

int main(int argc, char** argv)
{
    const char* dir = argc > 1 ? argv[1] : "build";
    const float inf = INFINITY, nan = NAN;
    if (load(dir, "arith")) {
        setf("a", 0, 1.5f, -2, 3, 0.25f); setf("b", 0, 2, 4, -0.5f, 8); setf("c", 0, 0.5f, 0.5f, 0.5f, 0.5f);
        if (run(NULL)) {
            expect4(out(0), 3, -8, -1.5f, 2, "mul");
            expect4(out(1), 3.5f, -7.5f, -1, 2.5f, "mad = src1 * src2 + src3");
            expect4(out(2), -6.5f, -6.5f, -6.5f, -6.5f, "dp3 (to every component)");
            expect4(out(3), -4.5f, -4.5f, -4.5f, -4.5f, "dp4");
            expect4(out(4), 2, 4, 3, 8, "max");
            expect4(out(5), 1.5f, -2, -0.5f, 0.25f, "min");
            expect4(out(6), 1, -2, 3, 0, "flr");
        }
        setf("a", 0, nan, 1, 5, -3); setf("b", 0, 1, nan, -7, -3.5f);
        if (run(NULL)) {
            expect4(out(4), 1, nan, 5, -3, "max = a > b ? a : b (NaN: the other / NaN)");
            expect4(out(5), 1, nan, -7, -3.5f, "min = a < b ? a : b (NaN: the other / NaN)");
        }
    }
    if (load(dir, "special")) {
        setf("a", 0, 1.5f, -2, 3, 0.25f); setf("b", 0, 2, 4, -0.5f, 16);
        setf("d", 0, inf, -inf, 2, nan); setf("e", 0, 0, 0, 3, 1);
        setf("arr", 0, 10, 10, 10, 10); setf("arr", 1, 2, 2, 2, 2); setf("arr", 2, 3, 3, 3, 3); setf("arr", 3, 4, 4, 4, 4);
        const float v1[4] = { 1.7f, 0, 0, 1 }, v2[4] = { -1.5f, 0, 0, 1 }, v3[4] = { 120, 0, 0, 1 };
        if (run(v1)) {
            expect4(out(0), 1, 1, 0, 1, "slt");
            expect4(out(1), 0, 0, 1, 0, "sge");
            expect4(out(2), -0.5f, -0.5f, -0.5f, -0.5f, "rcp of a.y");
            expect4(out(3), 0.25f, 0.25f, 0.25f, 0.25f, "rsq of b.w");
            expect4(out(4), 0, 0, 6, nan, "mul: inf * 0 = 0, NaN * 1 = NaN");
            expect4(out(5), 3, 3, 3, 3, "mova 1.7 -> 1, arr[a0.x+1]");
            expect4(out(6), -0.25f, -3, 2, -1.5f, "-a.wzyx");
        }
        if (run(v2)) expect4(out(5), 10, 10, 10, 10, "mova -1.5 -> -1 (toward zero), arr[a0.x+1]");
        if (run(v3)) expect4(out(5), 1, 1, 1, 1, "relative index past c95 reads (1, 1, 1, 1)");
    }
    if (load(dir, "flow")) {
        setf("arr", 0, 1, 2, 3, 4); setf("arr", 1, 10, 20, 30, 40); setf("arr", 2, 100, 200, 300, 400); setf("arr", 3, 1000, 2000, 3000, 4000);
        setb("b0", 1); setb("b1", 0); seti("li", 2, 0, 1);
        if (run(NULL)) {
            expect4(out(0), 1, 1, 1, 1, "ifu b0 (true)");
            expect4(out(1), 0, 0, 0, 0, "jmpu !b1 (b1 false: jumps)");
            expect4(out(2), 3, 3, 3, 3, "loop count = i.x + 1");
            expect4(out(3), 111, 222, 333, 444.5f, "aL = i.y, += i.z; call");
        }
        setb("b0", 0); setb("b1", 1); seti("li", 0, 1, 1);
        if (run(NULL)) {
            expect4(out(0), 0, 0, 0, 0, "ifu b0 (false: else)");
            expect4(out(1), 1, 1, 1, 1, "jmpu !b1 (b1 true: falls through)");
            expect4(out(2), 1, 1, 1, 1, "loop once");
            expect4(out(3), 10, 20, 30, 40.5f, "aL starts at i.y");
        }
    }
    /* attribute loader */
    {
        float v[4];
        const uint8_t sb[4] = { 0xFF, 0x80, 0x7F, 0x01 };
        pica_load_attr(sb, 0, 3, v); expect4(v, -1, -128, 127, 1, "BYTE x3 (w default 1)");
        pica_load_attr(sb, 1, 2, v); expect4(v, 255, 128, 0, 1, "UBYTE x2 (z 0, w 1)");
        const uint8_t sh[4] = { 0x00, 0x80, 0xFF, 0x7F };
        pica_load_attr(sh, 2, 2, v); expect4(v, -32768, 32767, 0, 1, "SHORT x2, little-endian");
        float f[2] = { 2.5f, -1 };
        pica_load_attr((const uint8_t*)f, 3, 1, v); expect4(v, 2.5f, 0, 0, 1, "FLOAT x1");
    }
    /* rules of the real PICA (hardware run 7): the model must refuse, not draw */
    {
        static const struct { const char* f; int b0, want; const char* what; } bad[] = {
            { "bad_twice", 1, -35, "output component written twice" }, { "bad_twice", 0, 0, "same shader, the path that writes it once" },
            { "bad_never", 0, -36, "output component never written" }, { "bad_never", 1, 0, "same shader, the path that writes it" },
            { "bad_mova", 0, -37, "two mova in a row" }, { "bad_mova", 1, 0, "mova, nop, mova" },
        };
        for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            if (!load(dir, bad[i].f)) continue;
            setb("b0", bad[i].b0);
            float in[16][4]; char err[200] = "";
            memset(in, 0, sizeof in);
            check(pica_vsh_run(&g_s, &g_u, (const float (*)[4])in, g_out, NULL, err, sizeof err) == bad[i].want, bad[i].what);
        }
        /* the game's shader: every combination of its bools keeps the rules */
        if (load(dir, "gx_xf")) {
            int badn = 0;
            char err[200] = "";
            for (unsigned b = 0; b < 1u << 13; b++) {
                float in[16][4];
                memset(in, 0, sizeof in);
                g_u.b = (uint16_t)b;
                if (pica_vsh_run(&g_s, &g_u, (const float (*)[4])in, g_out, NULL, err, sizeof err)) badn++;
            }
            if (badn) printf("  gx_xf.v.pica: %d of 8192 bool sets break a rule: %s\n", badn, err);
            check(badn == 0, "gx_xf.v.pica keeps the hardware rules for all 8192 bool sets");
        }
    }
    printf("%d checks, %d failed\n", oks + fails, fails);
    return fails != 0;
}
