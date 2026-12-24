/* test_wii_xf_fold.c - wii_xf_fold.c (the shader's short paths): random draws through the real vertex shader binary
 * (gx_xf.shbin, run by wii_pica_vsh.c), once by the general path with wii_gx_xf_uniforms' values, once by the path wii_xf_fold
 * chose, with its values and the inputs wii_xf_layout_fold gives it (everything it must not read is set to nonsense): the
 * outputs must agree (position 1e-5 of the largest component, colour half a step of 255, texcoords 1e-3; 3 % for WII_XF_FAST
 * with 8-bit normals). What cannot be folded must be refused, what can must take the shortest path. wii_xf_box_outside
 * against the eight corners. What it does NOT check: the PICA itself (the model computes in float32).
 *   test_wii_xf_fold.sh builds the shader and runs this */
#include "wii_pica_vsh.h"
#include "wii_xf_fold.h"
#include "wii_xf_layout.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned long fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (fails++ < 20) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static uint32_t rs = 7;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static unsigned R(unsigned n) { return rnd() % n; }
static float rf(float a) { return a * (float)((int)R(200001) - 100000) / 100000.0f; }
static PicaShbin sh; static WiiGxXfLoc loc;
static int get(void* u, const char* name, int* count) { int i = -1, n = 0; (void)u; if (!pica_shbin_uniform(&sh, name, &i, &n)) return -1; *count = n; return i; }
static float xfm[WII_GX_XF_ROWS * 4];
/* a random rotation times s, as 3 rows of 4 (translation t) */
static void rot(float* m, float s, float t)
{
    float a[3], b[3], c[3], l;
    do { for (int i = 0; i < 3; i++) a[i] = rf(1); l = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); } while (l < 0.2f);
    for (int i = 0; i < 3; i++) a[i] /= l;
    do { for (int i = 0; i < 3; i++) b[i] = rf(1); const float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; for (int i = 0; i < 3; i++) b[i] -= d * a[i]; l = sqrtf(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]); } while (l < 0.2f);
    for (int i = 0; i < 3; i++) b[i] /= l;
    c[0] = a[1] * b[2] - a[2] * b[1]; c[1] = a[2] * b[0] - a[0] * b[2]; c[2] = a[0] * b[1] - a[1] * b[0];
    if (R(2)) for (int i = 0; i < 3; i++) c[i] = -c[i];           /* mirrored: the length stays */
    for (int i = 0; i < 3; i++) { m[i] = s * a[i]; m[4 + i] = s * b[i]; m[8 + i] = s * c[i]; m[4 * i + 3] = t ? rf(t) : 0.0f; }
}
static int shader(const PicaVshUniforms* u, const float in[16][4], float o[5][4])
{
    float out[16][4]; char err[160]; PicaVshStats st = {0, 0};
    memset(out, 0, sizeof out);
    if (pica_vsh_run(&sh, u, in, out, &st, err, sizeof err)) { printf("shader: %s\n", err); return -1; }
    static const unsigned sem[5] = {PICA_OUT_POSITION, PICA_OUT_COLOR, PICA_OUT_TEXCOORD0, PICA_OUT_TEXCOORD1, PICA_OUT_TEXCOORD2};
    for (int i = 0; i < 5; i++) pica_vsh_output(&sh, (const float (*)[4])out, sem[i], o[i]);
    return (int)st.instr;
}
int main(int argc, char** argv)
{
    char err[200];
    if (argc < 2 || pica_shbin_load(&sh, argv[1], 0, err, sizeof err)) { printf("FAIL: shader %s\n", argc < 2 ? "missing" : err); return 1; }
    CHECK(!wii_gx_xf_locate(&loc, get, NULL), "uniforms");
    CHECK(loc.b_fast >= 0, "the short path's registers are not in the order wii_xf_fold.c fills them");
    static WiiGxXf x; static WiiXfFold fo;
    float (*const c)[4] = fo.c;
    unsigned taken[4] = {0}, outside = 0, boxes = 0; int instr[4] = {0};
    double worst_p = 0, worst_c = 0, worst_t = 0, worst_n = 0;
    for (int n = 0; n < 60000; n++) {
        memset(&x, 0, sizeof x);
        x.xfm = xfm;
        for (int i = 0; i < 22; i++) if (!n || !R(6)) { if (R(2)) rot(xfm + 12 * i, (float)exp2(rf(6)), R(2) ? 500 : 0); else for (int k = 0; k < 12; k++) xfm[12 * i + k] = rf(4); }
        const float persp = R(2) ? 1.0f : 0.0f;
        float clip[4][4]; memset(clip, 0, sizeof clip);
        clip[0][0] = 0.5f + rf(0.3f); clip[1][1] = 0.7f + rf(0.3f); clip[2][2] = rf(0.01f); clip[2][3] = rf(10);
        clip[0][3] = persp ? 0 : rf(1); clip[1][3] = persp ? 0 : rf(1); clip[0][2] = persp ? rf(1) : 0; clip[3][2] = -persp; clip[3][3] = 1 - persp;
        if (!R(8)) for (int i = 0; i < 16; i++) clip[i / 4][i % 4] = rf(2);
        memcpy(x.view_clip, clip, sizeof clip);
        static const float ident[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
        const float ps = (float)exp2(-(double)R(12));
        x.pscale[0] = x.pscale[1] = ps; x.pscale[2] = R(4) ? ps : 0; x.pscale[3] = 1;
        int must_refuse = 0;
        for (int k = 0; k < 4; k++) {
            const unsigned w = R(40);
            x.cacst[k] = 1;
            if (w < 14) x.csel[k] = 1;
            else if (w < 24) x.cmat[k] = (float)R(256);
            else if (w < 30) { x.csel[k] = 1; x.cacst[k] = (float)R(256) / 255.0f; }
            else if (w < 36) { x.cmat[k] = (float)R(256); x.casel[k] = 1 / 255.0f; x.cacst[k] = 0; }
            else if (w < 39) { x.cmat[k] = (float)R(256); x.cacst[k] = (float)R(256) / 255.0f; }
            else { x.csel[k] = 1; x.casel[k] = 1 / 255.0f; x.cacst[k] = 0; must_refuse = 1; }
        }
        for (int i = 0; i < 4; i++) x.in[WII_GX_XF_IDX].fixed[i] = (float)(3 * R(22));
        x.in[WII_GX_XF_POS].fmt = WII_GX_XF_SHORT; x.in[WII_GX_XF_POS].cnt = 3; x.in[WII_GX_XF_POS].stride = 8;
        x.in[WII_GX_XF_COL].fmt = WII_GX_XF_UBYTE; x.in[WII_GX_XF_COL].cnt = 4; x.in[WII_GX_XF_COL].stride = 4; x.in[WII_GX_XF_COL].off = 64;
        const int skin = !R(4);                  /* animated: the rows per vertex */
        int soft = 0, want = WII_XF_FAST;        /* the path it should take */
        x.nrm_unit = R(10) != 0; x.nrm_same = R(12) != 0;
        const float len = 1.0f + rf(0.012f);     /* what 8-bit normals are off by; every vertex the same here, the worst case */
        /* units: 0 plain, 1 normals; the normals' matrix (one for all units that use them, or not) */
        const int nrow = 3 * (int)R(22), odd = !R(12), other = !R(12);
        int nn = 0;
        const float ns = (float)exp2(-(double)R(12));
        unsigned rows_used = 0;
        for (int u = 0; u < 3; u++) {
            x.u_on[u] = R(4) != 0; x.u_stq[u] = R(2); x.u_dual[u] = R(2);
            x.u_norm[u] = x.u_dual[u] && R(2);
            const float s = (float)exp2(-(double)R(12));
            WiiGxXfInput* in = &x.in[WII_GX_XF_SRC0 + u];
            in->fmt = WII_GX_XF_FLOAT; in->cnt = 3; in->stride = 12; in->off = 128 + 64 * (unsigned)u;
            x.us[u][0] = x.us[u][1] = s; x.us[u][2] = R(2) ? s : 0; x.us[u][3] = 0;
            x.uo[u][0] = x.uo[u][1] = 0; x.uo[u][2] = x.us[u][2] != 0 ? 0 : 1; x.uo[u][3] = 1;
            for (int i = 0; i < 2; i++) for (int k = 0; k < 4; k++) x.up[u][i][k] = rf(3);
            x.up[u][2][3] = R(3) ? 1 : 0.5f + rf(0.4f);
            x.uk[u][0] = rf(4); x.uk[u][1] = rf(4);
            if (!x.u_on[u]) { in->cnt = 0; in->fixed[0] = in->fixed[1] = in->fixed[2] = 0; in->fixed[3] = 1; continue; }
            if (x.u_norm[u]) {
                x.u_stq[u] = 1; for (int k = 0; k < 3; k++) x.us[u][k] = ns; x.uo[u][2] = 0;
                x.in[WII_GX_XF_IDX].fixed[1 + u] = (float)nrow;
                in->off = 320;                   /* the same array */
                if (nn && odd) { x.us[u][0] *= 2; must_refuse = 1; }      /* other normals than the first unit's */
                nn++;
            } else if (x.u_stq[u] && !x.u_dual[u] && !skin) x.in[WII_GX_XF_IDX].fixed[1 + u] = (float)(60 + 0 * u);   /* row 60..62: q */
            if (!x.u_norm[u]) rows_used |= 1u << (unsigned)x.in[WII_GX_XF_IDX].fixed[1 + u] / 3;
        }
        {   /* the matrices: normals first, then what the plain units with a third row need */
            float* m = xfm + 4 * nrow;
            const unsigned w = R(12);
            if (nn) {
                if (w < 4) { for (int k = 0; k < 12; k++) m[k] = rf(4); m[3] = m[7] = m[11] = 0; m[0] += 5; m[5] += 5; m[10] += 5; want = WII_XF_NORMAL; }     /* stretched */
                else rot(m, (float)exp2(rf(6)), w == 4 ? 50 : 0);
                if (w == 4 || !x.nrm_unit) want = WII_XF_NORMAL;
                soft = want == WII_XF_FAST;
                if (nn > 1 && !skin && other) {  /* the last unit through another matrix: fine only while it is a rotation */
                    int l = 2; while (!(x.u_on[l] && x.u_norm[l])) l--;
                    const int r2 = nrow >= 54 ? 3 : nrow + 3;
                    x.in[WII_GX_XF_IDX].fixed[1 + l] = (float)r2;
                    if (R(2)) memcpy(xfm + 4 * r2, m, 48);                /* the same numbers in other rows */
                    else { rot(xfm + 4 * r2, 1, 0); if (want != WII_XF_FAST) must_refuse = 1; }
                    if (rows_used >> r2 / 3 & 1) must_refuse = must_refuse ? must_refuse : -1;
                }
            }
            if (nn && (rows_used >> nrow / 3 & 1)) must_refuse = must_refuse ? must_refuse : -1;       /* a plain unit reads the same rows: anything goes */
            for (int u = 0; u < 3; u++) if (x.u_on[u] && !x.u_norm[u] && x.u_stq[u] && !x.u_dual[u]) {       /* q from the third matrix row */
                float* q = xfm + 4 * (int)x.in[WII_GX_XF_IDX].fixed[1 + u];
                if (skin || nrow == 60) { if (q[8] != 0 || q[9] != 0 || (q[10] != 0 && x.us[u][2] != 0)) must_refuse = 1; }
                else if (R(3)) { q[8] = q[9] = q[10] = 0; q[11] = 1 + rf(0.5f); }
                else if (q[8] != 0 || q[9] != 0 || (q[10] != 0 && x.us[u][2] != 0)) must_refuse = 1;
            }
            int l60 = 0; for (int u = 0; u < 3; u++) if (x.u_on[u] && !x.u_norm[u] && x.u_stq[u] && !x.u_dual[u]) l60++;
            if (l60 > 1) must_refuse = must_refuse ? must_refuse == 1 ? -1 : must_refuse : -1;                /* they write the same rows */
        }
        for (int u = 0; u < 3; u++) if (x.u_on[u] && x.u_dual[u] && !R(12)) { x.up[u][2][0] = 0.25f; must_refuse = 1; }     /* q per vertex by the post matrix */
        if (skin) {
            want = WII_XF_SKIN; soft = 0;
            x.in[WII_GX_XF_IDX].fmt = WII_GX_XF_UBYTE; x.in[WII_GX_XF_IDX].cnt = 4; x.in[WII_GX_XF_IDX].stride = 4; x.in[WII_GX_XF_IDX].off = 96;
            x.idx_vtx = (uint8_t)R(2);
            for (int u = 0; u < 3; u++) if (x.u_on[u] && x.u_norm[u]) x.idx_vtx |= (uint8_t)(2u << u);
            if (nn > 1 && !x.nrm_same) must_refuse = 1;
            if (!R(12)) for (int u = 0; u < 3; u++) if (x.u_on[u] && !x.u_norm[u]) { x.idx_vtx |= (uint8_t)(2u << u); must_refuse = 1; break; }
        }
        const int got = wii_xf_fold(&x, (const float (*)[4])clip, &fo);
        if (must_refuse >= 0) CHECK(got == (must_refuse ? WII_XF_GENERAL : want), "draw %d: path %d, want %d (why %d, %d normals)", n, got, must_refuse ? 0 : want, wii_xf_fold_why, nn);
        taken[got]++;
        if (!got) continue;
        PicaVshUniforms g, f;
        memset(&g, 0, sizeof g); memset(&f, 0, sizeof f);
        for (int r = 0; r < 96; r++) for (int k = 0; k < 4; k++) f.f[r][k] = 1e6f;       /* the short paths read their vectors only */
        pica_vsh_apply_consts(&sh, &g); pica_vsh_apply_consts(&sh, &f);
        memcpy(g.f[loc.xfm], xfm, sizeof xfm);
        wii_gx_xf_uniforms(&x, &loc, ident, g.f, &g.b);
        if (got == WII_XF_SKIN) memcpy(f.f[loc.xfm], xfm, sizeof xfm);
        memcpy(f.f[loc.proj], c, fo.n * sizeof c[0]);
        f.b = wii_xf_fold_bools(&fo, &loc, (uint16_t)rnd());      /* whatever the bools were before */
        static uint8_t data[512] __attribute__((aligned(16)));
        for (int t = 0; t < 4; t++) {
            float in[16][4], fin[16][4], go[5][4], fout[5][4];
            memset(in, 0, sizeof in);
            int16_t* ps3 = (int16_t*)(void*)data; for (int k = 0; k < 3; k++) { ps3[k] = (int16_t)rf(4000); in[0][k] = ps3[k]; }
            ps3[3] = (int16_t)rnd(); in[0][3] = ps3[3];          /* the padding: must not matter */
            for (int k = 0; k < 4; k++) { data[64 + k] = (uint8_t)R(256); in[1][k] = data[64 + k]; }
            for (int i2 = 0; i2 < 48; i2++) ((float*)(void*)(data + 128))[i2] = floorf(rf(4000));
            { float r[12]; rot(r, len / ns, 0); memcpy(data + 320, r, 12); }      /* the normal */
            for (int u = 0; u < 3; u++) {
                if (x.in[2 + u].cnt) memcpy(in[2 + u], data + x.in[2 + u].off, 12); else memcpy(in[2 + u], x.in[2 + u].fixed, 16);
                in[2 + u][3] = 1;
            }
            memcpy(in[5], x.in[WII_GX_XF_IDX].fixed, 16);
            if (skin) {                          /* this vertex's rows; the units with normals use the same one */
                const uint8_t nr = (uint8_t)(3 * R(22));
                for (int k = 0; k < 4; k++) { if (x.idx_vtx >> k & 1) in[5][k] = k && x.u_norm[k - 1] && x.u_on[k - 1] ? nr : (float)(3 * R(22)); data[96 + k] = (uint8_t)in[5][k]; }
            }
            for (int i2 = 0; i2 < 16; i2++) for (int k = 0; k < 4; k++) fin[i2][k] = 1e6f;
            WiiXfLayout lay; const float fill[4] = {rf(9), rf(9), rf(9), rf(9)};
            wii_xf_layout_fold(&x, data, got, fo.norm, &lay);
            CHECK(!wii_xf_layout_hw_bad(&lay), "draw %d: layout breaks a hardware rule", n);
            wii_xf_layout_load(&lay, 0, fill, fin);
            const int a = shader(&g, (const float (*)[4])in, go), b = shader(&f, (const float (*)[4])fin, fout);
            CHECK(a > 0 && b > 0, "shader error");
            if (a > instr[0]) instr[0] = a;
            if (b > instr[got]) instr[got] = b;
            double m = 1e-6, e = 0;
            for (int k = 0; k < 4; k++) if (fabs(go[0][k]) > m) m = fabs(go[0][k]);
            /* the general path's own terms can be much larger than the sum */
            if (got != WII_XF_SKIN) for (int k = 0; k < 4; k++) { double s2 = 0; for (int j = 0; j < 3; j++) s2 += fabs((double)c[k][j] * in[0][j]); s2 += fabs(c[k][3]); if (s2 > m) m = s2; }
            else for (int k = 0; k < 4; k++) {   /* |clip| * |view| */
                double s2 = fabs(clip[k][3]);
                for (int j = 0; j < 3; j++) { const float* q = xfm + 4 * ((int)in[5][0] + j); s2 += fabs(clip[k][j]) * (fabs((double)q[0] * in[0][0] * x.pscale[0]) + fabs((double)q[1] * in[0][1] * x.pscale[1]) + fabs((double)q[2] * in[0][2] * x.pscale[2]) + fabs(q[3])); }
                if (s2 > m) m = s2;
            }
            for (int k = 0; k < 4; k++) { const double d = fabs((double)go[0][k] - fout[0][k]) / m; if (d > e) e = d; }
            if (e > worst_p) worst_p = e;
            CHECK(e < 1e-5, "draw %d: position %g %g %g %g / %g %g %g %g", n, fout[0][0], fout[0][1], fout[0][2], fout[0][3], go[0][0], go[0][1], go[0][2], go[0][3]);
            for (int k = 0; k < 4; k++) { const double d = fabs((double)go[1][k] - fout[1][k]) * 255; if (d > worst_c) worst_c = d; CHECK(d < 0.501, "draw %d: colour %d %g / %g", n, k, fout[1][k] * 255, go[1][k] * 255); }
            for (int u = 0; u < 3; u++) for (int k = 0; k < 2; k++) {
                const int nu = x.u_on[u] && x.u_norm[u];
                double mt = 1, s2 = fabs(c[6 + 2 * u + k][3]);
                for (int j = 0; j < 3; j++) s2 += fabs((double)c[6 + 2 * u + k][j] * (nu && got != WII_XF_FAST ? 1.0 : in[2 + u][j]));
                if (s2 > mt) mt = s2;
                const double d = fabs((double)go[2 + u][k] - fout[2 + u][k]) / mt;
                double* const w = nu && soft ? &worst_n : &worst_t;
                if (d > *w) *w = d;
                CHECK(d < (nu && soft ? 0.03 : 1e-3), "draw %d (path %d): unit %d texcoord %d: %g / %g", n, got, u, k, fout[2 + u][k], go[2 + u][k]);
            }
        }
        if (got == WII_XF_SKIN) continue;
        boxes++;
        /* the box test: exactly the draws all of whose corners are outside one side */
        float box[6]; const float big = R(2) ? 60 : 4000, cx = rf(8000), cy = rf(8000), cz = rf(8000);
        box[0] = cx - big; box[1] = cy - big; box[2] = cz - big; box[3] = cx + big; box[4] = cy + big; box[5] = cz + big;
        double mx[6]; for (int s = 0; s < 6; s++) mx[s] = -1e300;
        double scale = 0;
        for (int k = 0; k < 8; k++) {
            double p[4]; const double q[3] = {box[k & 1 ? 3 : 0], box[k & 2 ? 4 : 1], box[k & 4 ? 5 : 2]};
            for (int i = 0; i < 4; i++) { p[i] = (double)c[i][0] * q[0] + (double)c[i][1] * q[1] + (double)c[i][2] * q[2] + c[i][3]; if (fabs(p[i]) > scale) scale = fabs(p[i]); }
            const double v[6] = {p[3] + p[0], p[3] - p[0], p[3] + p[1], p[3] - p[1], p[3] + p[2], -p[2]};
            for (int s = 0; s < 6; s++) if (v[s] > mx[s]) mx[s] = v[s];
        }
        int gone = 0, near = 0;
        for (int s = 0; s < 6; s++) { gone |= mx[s] < 0; near |= fabs(mx[s]) < 1e-4 * scale; }
        const int o = wii_xf_box_outside((const float (*)[4])c, box);
        if (!near) CHECK(o == gone, "draw %d: box outside %d, want %d", n, o, gone);
        outside += o != 0;
    }
    CHECK(taken[0] > 5000 && taken[1] > 5000 && taken[2] > 5000 && taken[3] > 3000 && outside > 500 && outside < boxes, "draws: %u %u %u %u, %u of %u boxes outside", taken[0], taken[1], taken[2], taken[3], outside, boxes);
    CHECK(instr[1] == 15 && instr[2] == 25 && instr[3] == 35 && instr[0] > 80, "instructions: %d / %d %d %d", instr[0], instr[1], instr[2], instr[3]);
    printf("wii_xf_fold: %lu checks, %lu failures; draws: %u short, %u with normals, %u with rows per vertex, %u general; %u of %u boxes off screen; at most: position %.1e, colour %.2f/255, texcoord %.1e, "
           "taken as of length 1 %.1e; %d / %d / %d instructions a vertex, general path up to %d\n", checks, fails, taken[1], taken[2], taken[3], taken[0], outside, boxes, worst_p, worst_c, worst_t, worst_n,
           instr[1], instr[2], instr[3], instr[0]);
    return fails != 0;
}
