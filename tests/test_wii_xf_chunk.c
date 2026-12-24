/* test_wii_xf_chunk.c - wii_xf_chunk.h: a part of a run may only be left out when no triangle of it can change a pixel.
 * Random meshes (sheets and closed bodies made of short strips and fans, in the vertex formats the game uses) before random cameras; what
 * is left out is checked triangle by triangle in double precision against the exact window and the exact winding. Then that it is
 * worth anything: how much of what could go does go. Then the window against the scissor's pixels, and the odd cases.
 * gcc -I. -I3ds/launcher/source test_wii_xf_chunk.c -lm */
#include "wii_xf_chunk.h"
#include "gx_scissor.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned long checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (fails++ < 20) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static uint32_t rs = 2463534242u;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static double uni(double a, double b) { return a + (b - a) * (rnd() >> 8) / 16777215.0; }

#define MAXV 6000
static float P[MAXV][3]; static unsigned nv; static uint16_t ix[3 * MAXV]; static unsigned ni;
static uint8_t data[MAXV * 16 + 16] __attribute__((aligned(16)));
static void vtx(double u, double v, int body, const double r[3])
{
    double p[3];
    if (body) { const double a = u * 6.283185307, b = (v - 0.5) * 3.14159265; p[0] = cos(a) * cos(b); p[1] = sin(b); p[2] = sin(a) * cos(b); }
    else { p[0] = 2 * u - 1; p[1] = 0.1 * sin(9 * u) * cos(7 * v); p[2] = 2 * v - 1; }
    for (int c = 0; c < 3; c++) P[nv][c] = (float)(p[c] * r[c]);
    nv++;
}
static void mesh(int fmt)
{
    const int gu = 4 + (int)(rnd() % 24), gv = 2 + (int)(rnd() % 14), body = rnd() & 1;
    const double s = fmt == WII_GX_XF_BYTE ? 120 : fmt == WII_GX_XF_SHORT ? uni(200, 30000) : pow(10, uni(-1, 4)), r[3] = {s, s * uni(0.05, 1), s * uni(0.2, 1)};
    nv = ni = 0;
    for (int j = 0; j < gv; j++)
        for (int i = 0; i < gu; ) {              /* a strip of 1 .. 6 quads of row j */
            const int n = 1 + (int)(rnd() % 6), e = i + n < gu ? i + n : gu; const unsigned b = nv;
            for (int k = i; k <= e; k++) { vtx((double)k / gu, (double)j / gv, body, r); vtx((double)k / gu, (double)(j + 1) / gv, body, r); }
            for (unsigned t = 0; t + 2 < nv - b; t++) { ix[ni++] = (uint16_t)(b + t); ix[ni++] = (uint16_t)(b + t + 1 + (t & 1)); ix[ni++] = (uint16_t)(b + t + 2 - (t & 1)); }
            i = e;
        }
    if (rnd() % 3 == 0 && nv + 3 * WII_XF_CHUNK_TRIS < MAXV) {        /* needles: corners almost in a line, whose normal is mostly rounding */
        for (unsigned t = 0; t < WII_XF_CHUNK_TRIS; t++) {
            const double a[3] = {uni(-r[0], r[0]), uni(-r[1], r[1]), uni(-r[2], r[2])}, b[3] = {uni(-r[0], r[0]), uni(-r[1], r[1]), uni(-r[2], r[2])}, f = uni(0.2, 0.8), e = pow(10, uni(-6, -3)) * s;
            for (int c = 0; c < 3; c++) { P[nv][c] = (float)a[c]; P[nv + 1][c] = (float)b[c]; P[nv + 2][c] = (float)(a[c] + (b[c] - a[c]) * f + uni(-e, e)); }
            for (int k = 0; k < 3; k++) ix[ni++] = (uint16_t)nv++;
        }
    }
    if (fmt != WII_GX_XF_FLOAT) for (unsigned v = 0; v < nv; v++) for (int c = 0; c < 3; c++) P[v][c] = rintf(P[v][c]);
}
static void store(WiiGxXfInput* in, int fmt, float box[6])
{
    memset(in, 0, sizeof *in);
    in->off = 16; in->fmt = (uint8_t)fmt; in->cnt = 3; in->stride = fmt == WII_GX_XF_FLOAT ? 12 : fmt == WII_GX_XF_SHORT ? 8 : 4;
    for (int c = 0; c < 3; c++) { box[c] = 1e30f; box[3 + c] = -1e30f; }
    for (unsigned v = 0; v < nv; v++)
        for (int c = 0; c < 3; c++) {
            uint8_t* q = data + 16 + v * in->stride; const float f = P[v][c];
            if (fmt == WII_GX_XF_FLOAT) memcpy(q + 4 * c, &f, 4); else if (fmt == WII_GX_XF_SHORT) { const int16_t h = (int16_t)f; memcpy(q + 2 * c, &h, 2); } else ((int8_t*)q)[c] = (int8_t)f;
            if (f < box[c]) box[c] = f;
            if (f > box[3 + c]) box[3 + c] = f;
        }
}
static void camera(float c[4][4], const float box[6])
{
    double R[3][3], size = 0, q[4], l = 0;
    for (int k = 0; k < 4; k++) { q[k] = uni(-1, 1); l += q[k] * q[k]; }
    l = sqrt(l); for (int k = 0; k < 4; k++) q[k] /= l;
    const double w = q[0], x = q[1], y = q[2], z = q[3];
    const double m[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)}, {2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)}, {2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)}};
    memcpy(R, m, sizeof R);
    for (int k = 0; k < 3; k++) if (box[3 + k] - box[k] > size) size = box[3 + k] - box[k];
    const double dist = size * pow(10, uni(-0.8, 1.2)), f = uni(0.6, 5), near = dist * 0.05, far = dist * 4 + size * 2;
    const double T[3] = {uni(-1, 1) * dist / f, uni(-1, 1) * dist / f, -dist};
    const int ortho = rnd() % 4 == 0, mirror = rnd() % 5 == 0;
    double view[3][4];
    for (int i = 0; i < 3; i++) { for (int k = 0; k < 3; k++) view[i][k] = R[i][k] * (mirror && i == 0 ? -1 : 1); view[i][3] = T[i]; }
    for (int k = 0; k < 4; k++) {
        const double one = k == 3;
        c[0][k] = (float)(ortho ? view[0][k] * f / dist : view[0][k] * f); c[1][k] = (float)(ortho ? view[1][k] * f / dist : view[1][k] * f);
        /* -w <= z <= 0: near -> 0, far -> -w */
        if (ortho) { c[2][k] = (float)((view[2][k] + one * near) / (far - near)); c[3][k] = (float)one; }
        else { c[2][k] = (float)((view[2][k] + one * near) * far / (far - near)); c[3][k] = (float)-view[2][k]; }
    }
}
/* can triangle t change a pixel? exact window, winding, and more area than rounding makes */
static int visible(unsigned t, const float c[4][4], const float win[4], unsigned cull)
{
    double q[3][4];
    for (int v = 0; v < 3; v++) for (int r = 0; r < 4; r++) q[v][r] = (double)c[r][0] * P[ix[t + (unsigned)v]][0] + (double)c[r][1] * P[ix[t + (unsigned)v]][1] + (double)c[r][2] * P[ix[t + (unsigned)v]][2] + c[r][3];
    for (int s = 0; s < 6; s++) {
        int out = 1;
        for (int v = 0; v < 3; v++) {
            const double X = q[v][0], Y = q[v][1], Z = q[v][2], W = q[v][3];
            out &= (s == 0 ? X - win[0] * W : s == 1 ? win[1] * W - X : s == 2 ? Y - win[2] * W : s == 3 ? win[3] * W - Y : s == 4 ? W + Z : -Z) < 0;
        }
        if (out) return 0;
    }
    double d = 0, a = 0;
    for (int k = 0; k < 3; k++) {
        const int i = (k + 1) % 3, j = (k + 2) % 3;
        const double u = q[k][0] * q[i][1] * q[j][3], v = q[k][0] * q[j][1] * q[i][3];
        d += u - v; a += fabs(u) + fabs(v);
    }
    if (fabs(d) < 1e-7 * a) return 0;
    return !cull || (cull == WII_PICA_CULL_CW ? d > 0 : cull == WII_PICA_CULL_CCW ? d < 0 : 0);
}
int main(void)
{
    static WiiXfChunk ch[MAXV]; static uint8_t drawn[MAXV];
    unsigned long long could[3] = {0}, did[3] = {0}, total = 0, pieces = 0, runs = 0, whole = 0, nothing = 0;
    for (int n = 0; n < 6000; n++) {
        static const int fm[3] = {WII_GX_XF_SHORT, WII_GX_XF_FLOAT, WII_GX_XF_BYTE};
        const int fmt = fm[n % 3];
        WiiGxXfInput in; float box[6], c[4][4], win[4] = {-1, 1, -1, 1};
        mesh(fmt); store(&in, fmt, box);
        if (rnd() % 8 == 0) ix[3 * (rnd() % (ni / 3)) + 1] = ix[0];      /* some odd triangles */
        const unsigned nc = wii_xf_chunk_count(ni);
        memset(ch, 0xA5, sizeof ch);
        CHECK(wii_xf_chunks_make(ch, &in, data, box, ix, ni), "no parts");
        CHECK(((uint8_t*)&ch[nc])[0] == 0xA5, "written past the end");
        for (int k = 0; k < 4; k++) {
            camera(c, box);
            if (rnd() & 1) { win[0] = (float)uni(-1, 0); win[1] = (float)uni(0, 1); win[2] = (float)uni(-1, 0); win[3] = (float)uni(0, 1); }
            const unsigned cull = rnd() % 3;
            WiiXfPiece pc[WII_XF_PIECES + 1]; pc[WII_XF_PIECES].n = 0xDEAD;
            const unsigned np = wii_xf_chunks_visible(ch, ni, box, (const float (*)[4])c, win, cull, pc);
            CHECK(np <= WII_XF_PIECES && pc[WII_XF_PIECES].n == 0xDEAD, "%u pieces", np);
            memset(drawn, 0, sizeof drawn);
            unsigned end = 0;
            for (unsigned p = 0; p < np; p++) {
                CHECK(pc[p].first >= end && pc[p].n && pc[p].first % 3 == 0 && pc[p].n % 3 == 0 && pc[p].first + pc[p].n <= ni, "piece %u: %u + %u of %u, behind %u", p, pc[p].first, pc[p].n, ni, end);
                end = pc[p].first + pc[p].n;
                for (unsigned t = pc[p].first; t < end && t < ni; t += 3) drawn[t / 3] = 1;
            }
            for (unsigned t = 0; t < ni; t += 3) {
                const int v = visible(t, (const float (*)[4])c, win, cull);
                CHECK(!v || drawn[t / 3], "mesh %d camera %d (format %d, cull %u): triangle %u of %u can be seen and is left out", n, k, fmt, cull, t / 3, ni / 3);
                could[cull] += !v; did[cull] += !drawn[t / 3];
            }
            total += ni / 3; runs++; pieces += np; whole += np == 1 && pc[0].n == ni; nothing += np == 0;
        }
    }
    for (int k = 0; k < 3; k++) CHECK((double)did[k] / (double)could[k] > (k ? 0.77 : 0.67), "cull %d: only %.1f %% of the invisible triangles are left out", k, 100.0 * did[k] / could[k]);
    CHECK(whole > 1000 && nothing > 500 && pieces > 2 * (runs - whole - nothing), "runs: %llu whole, %llu gone, %llu pieces of %llu", whole, nothing, pieces, runs);
    /* the window holds every pixel the scissor lets through */
    for (int n = 0; n < 20000; n++) {
        WiiPicaState st; float w[4]; uint32_t b[4]; memset(&st, 0, sizeof st);
        st.sc_x0 = (int16_t)(rnd() % 700); st.sc_x1 = (int16_t)(st.sc_x0 + 1 + (int)(rnd() % 640)); st.sc_y0 = (int16_t)(rnd() % 560); st.sc_y1 = (int16_t)(st.sc_y0 + 1 + (int)(rnd() % 528));
        const int flip = rnd() & 1, big = rnd() & 1, pw = big ? 512 : 320, ph = big ? 512 : 264;
        if (!gx_scissor_box(st.sc_x0, st.sc_y0, st.sc_x1, st.sc_y1, pw, ph, flip, b)) continue;
        wii_xf_window(&st, flip, w);
        CHECK(w[0] <= 2.0f * (float)b[0] / (float)pw - 1 && w[1] >= 2.0f * (float)b[2] / (float)pw - 1 && w[2] <= 2.0f * (float)b[1] / (float)ph - 1 && w[3] >= 2.0f * (float)b[3] / (float)ph - 1,
              "window %g %g %g %g, pixels %u %u .. %u %u of %d %d", w[0], w[1], w[2], w[3], b[0], b[1], b[2], b[3], pw, ph);
        CHECK(w[0] >= -1 && w[1] <= 1 && w[2] >= -1 && w[3] <= 1, "window past the picture");
        CHECK(w[0] > 2.0f * (float)b[0] / (float)pw - 1 - 0.03f && w[3] < 2.0f * (float)b[3] / (float)ph - 1 + 0.04f, "window far too large");
    }
    /* more visible stretches than pieces: flakes in a row, three parts facing us, three away: the last piece takes the rest */
    {
        WiiGxXfInput in; float box[6]; const float c[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 0, -0.5f}, {0, 0, 0, 1}}, win[4] = {-1, 1, -1, 1}; WiiXfPiece pc[WII_XF_PIECES + 1];
        nv = ni = 0;
        for (unsigned t = 0; t < 80 * 3 * WII_XF_CHUNK_TRIS; t++) {
            const float x = -0.9f + 1.8f * (float)(t % 100) / 100, y = -0.9f + 1.8f * (float)(t / 100 % 30) / 30; const int away = t / (3 * WII_XF_CHUNK_TRIS) & 1;
            const float q[3][3] = {{x, y, 0}, {x + 0.01f, y, 0}, {x, y + 0.01f, 0}};        /* against the clock */
            for (int k = 0; k < 3; k++) { memcpy(P[nv], q[away ? 2 - k : k], 12); ix[ni++] = (uint16_t)nv++; }
        }
        store(&in, WII_GX_XF_FLOAT, box); wii_xf_chunks_make(ch, &in, data, box, ix, ni);
        pc[WII_XF_PIECES].first = pc[WII_XF_PIECES].n = 0xDEAD;
        const unsigned np = wii_xf_chunks_visible(ch, ni, box, c, win, WII_PICA_CULL_CW, pc);
        unsigned long lost = 0, end = 0;
        for (unsigned p = 0; p < np && p < WII_XF_PIECES; p++) { for (unsigned t = (unsigned)end; t < pc[p].first; t += 3) lost += (t / 3 / (3 * WII_XF_CHUNK_TRIS) & 1) == 0; end = pc[p].first + pc[p].n; }
        for (unsigned t = (unsigned)end; t < ni; t += 3) lost += (t / 3 / (3 * WII_XF_CHUNK_TRIS) & 1) == 0;
        CHECK(np == WII_XF_PIECES && pc[WII_XF_PIECES].first == 0xDEAD && pc[0].n == 9 * WII_XF_CHUNK_TRIS && !lost && end <= ni, "a run of 40 stretches: %u pieces, %lu triangles lost", np, lost);
    }
    /* odd cases: a flat box, one point, no numbers, a matrix of zeros or NaN: nothing is left out for no reason */
    {
        WiiGxXfInput in; float box[6], c[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 0, -0.5f}, {0, 0, 0, 1}}; const float win[4] = {-1, 1, -1, 1}; WiiXfPiece pc[WII_XF_PIECES];
        const uint16_t id[6] = {0, 1, 2, 0, 2, 3};
        static const float sq[4][3] = {{-0.5f, 0.5f, 0}, {0.5f, 0.5f, 0}, {0.5f, -0.5f, 0}, {-0.5f, -0.5f, 0}};   /* clockwise */
        nv = 4; memcpy(P, sq, sizeof sq); store(&in, WII_GX_XF_FLOAT, box); memcpy(ix, id, sizeof id);
        CHECK(wii_xf_chunks_make(ch, &in, data, box, id, 6), "flat");
        CHECK(wii_xf_chunks_visible(ch, 6, box, (const float (*)[4])c, win, 0, pc) == 1 && pc[0].n == 6, "flat, both sides");
        CHECK(wii_xf_chunks_visible(ch, 6, box, (const float (*)[4])c, win, WII_PICA_CULL_CCW, pc) == 1, "clockwise, the others dropped");
        CHECK(wii_xf_chunks_visible(ch, 6, box, (const float (*)[4])c, win, WII_PICA_CULL_CW, pc) == 0, "clockwise ones dropped");
        c[3][3] = 0; c[2][3] = 0; c[0][0] = c[1][1] = 0;
        CHECK(wii_xf_chunks_visible(ch, 6, box, (const float (*)[4])c, win, WII_PICA_CULL_CW, pc) == 1, "a matrix of zeros");
        c[0][0] = NAN; CHECK(wii_xf_chunks_visible(ch, 6, box, (const float (*)[4])c, win, WII_PICA_CULL_CW, pc) == 1, "NaN in the matrix");
        box[0] = -1e30f; box[3] = 1e30f; CHECK(!wii_xf_chunks_make(ch, &in, data, box, id, 6), "a box without end");
    }
    printf("run parts: %lu checks, %lu failures; %llu runs, %llu whole, %llu gone, %.1f pieces for the others; left out of the invisible triangles: %.1f %% (no cull mode), %.1f %%, %.1f %%\n", checks, fails, runs, whole, nothing,
           (double)(pieces - whole) / (double)(runs - whole - nothing), 100.0 * did[0] / could[0], 100.0 * did[1] / could[1], 100.0 * did[2] / could[2]);
    return fails != 0;
}
