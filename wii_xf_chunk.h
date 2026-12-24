/* wii_xf_chunk.h - which parts of a run the GPU need not see (2026-12-23, hardware run 10 = CIA 40: 46 - 65 thousand vertices a frame
 * on the opened world map, 16 - 21 ms of GPU time, ~0.27 us each; runs that are wholly off screen were left out already).
 *
 * The runs of the vertex cache are drawn again and again, so their triangles are looked at once, WII_XF_CHUNK_TRIS at a time in the
 * order they are drawn in: the box of their positions and the range of their planes. Each frame the run's matrix gives the planes
 * of the visible window and the place of the eye in the run's own space; a chunk whose box is outside one side of the window, or whose
 * triangles all show the side the cull mode drops, is left out. What stays is drawn in the same order as before.
 * Whole numbers and rounded outwards: a chunk is only left out when no triangle of it can change a pixel (test_xf_chunk.c).
 * Header only: wii_gx.c makes them, gx_citro.c and tools/gx_replay.c ask. */
#ifndef WII_XF_CHUNK_H
#define WII_XF_CHUNK_H
#include <math.h>
#include <stdint.h>
#include "wii_gx.h"

#ifndef WII_XF_CHUNK_TRIS
#define WII_XF_CHUNK_TRIS 8u
#endif
#define WII_XF_CHUNK_GAP 1u              /* so many hidden chunks between two visible ones are drawn along: a draw less */
#define WII_XF_PIECES 24u                /* a run is drawn in at most so many pieces */

typedef struct WiiXfChunk {
    uint8_t lo[3], hi[3];                /* its box, in 255ths of the run's box */
    int8_t nlo[4], nhi[4];               /* its triangles' planes: unit normal and distance from the box's middle / the box's radius, in 127ths */
} WiiXfChunk;
typedef struct WiiXfPiece { uint32_t first, n; } WiiXfPiece;     /* indices */

static inline unsigned wii_xf_chunk_count(unsigned nidx) { return (nidx / 3 + WII_XF_CHUNK_TRIS - 1) / WII_XF_CHUNK_TRIS; }

static inline void wii_xf_chunk_pos(const WiiGxXfInput* in, const uint8_t* data, unsigned v, float p[3])
{
    const uint8_t* q = data + in->off + (uint32_t)v * in->stride;
    p[0] = p[1] = p[2] = 0;
    for (unsigned c = 0; c < in->cnt && c < 3; c++)
        p[c] = in->fmt == WII_GX_XF_FLOAT ? ((const float*)(const void*)q)[c] : in->fmt == WII_GX_XF_SHORT ? (float)((const int16_t*)(const void*)q)[c] :
               in->fmt == WII_GX_XF_BYTE ? (float)((const int8_t*)q)[c] : (float)q[c];
}

/* the chunks of a run into o[wii_xf_chunk_count(nidx)]; box: WiiGxXf box. 0: none (positions that are no numbers) */
static inline int wii_xf_chunks_make(WiiXfChunk* o, const WiiGxXfInput* pos, const uint8_t* data, const float box[6], const uint16_t* idx, unsigned nidx)
{
    float k[3], m[3], r = 0;
    for (int c = 0; c < 3; c++) {
        const float d = box[3 + c] - box[c];
        if (!(d >= 0 && d < 1e9f)) return 0;
        k[c] = d > 0 ? 255.0f / d : 0; m[c] = (box[c] + box[3 + c]) * 0.5f; r += d * d * 0.25f;
    }
    r = sqrtf(r);
    const float ir = r > 0 ? 1.0f / r : 0;
    const unsigned n = wii_xf_chunk_count(nidx);
    for (unsigned i = 0; i < n; i++, o++) {
        const unsigned end = (i + 1) * 3 * WII_XF_CHUNK_TRIS < nidx / 3 * 3 ? (i + 1) * 3 * WII_XF_CHUNK_TRIS : nidx / 3 * 3;
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f}, nl[4] = {1, 1, 1, 1}, nh[4] = {-1, -1, -1, -1};
        int any = 0, unsure = 0;
        for (unsigned t = i * 3 * WII_XF_CHUNK_TRIS; t < end; t += 3) {
            float p[3][3];
            for (int v = 0; v < 3; v++) {
                wii_xf_chunk_pos(pos, data, idx[t + (unsigned)v], p[v]);
                for (int c = 0; c < 3; c++) { if (p[v][c] < lo[c]) lo[c] = p[v][c]; if (p[v][c] > hi[c]) hi[c] = p[v][c]; }
            }
            const float a[3] = {p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2]}, b[3] = {p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2]};
            const float w[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
            const float l = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
            const float s = sqrtf((a[0] * a[0] + a[1] * a[1] + a[2] * a[2]) * (b[0] * b[0] + b[1] * b[1] + b[2] * b[2]));
            if (s == 0 || (idx[t] == idx[t + 1] || idx[t] == idx[t + 2] || idx[t + 1] == idx[t + 2])) continue;     /* no area */
            if (!(l > 2e-3f * s) || !(l < 1e30f)) { unsure = 1; continue; }      /* a sliver: its normal is mostly rounding */
            const float q[4] = {w[0] / l, w[1] / l, w[2] / l, -(w[0] * (p[0][0] - m[0]) + w[1] * (p[0][1] - m[1]) + w[2] * (p[0][2] - m[2])) / l * ir};
            for (int c = 0; c < 4; c++) { if (q[c] < nl[c]) nl[c] = q[c]; if (q[c] > nh[c]) nh[c] = q[c]; }
            any = 1;
        }
        for (int c = 0; c < 3; c++) {
            const float x = floorf((lo[c] - box[c]) * k[c] - 0.01f), y = ceilf((hi[c] - box[c]) * k[c] + 0.01f);
            o->lo[c] = (uint8_t)(x < 0 ? 0 : x > 255 ? 255 : x); o->hi[c] = (uint8_t)(y > 255 ? 255 : y < 0 ? 0 : y);
        }
        for (int c = 0; c < 4; c++) {
            const float x = floorf(nl[c] * 127.0f - 0.02f), y = ceilf(nh[c] * 127.0f + 0.02f);
            o->nlo[c] = (int8_t)(unsure ? -128 : !any ? 0 : x < -128 ? -128 : x); o->nhi[c] = (int8_t)(unsure ? 127 : !any ? 0 : y > 127 ? 127 : y);
        }
    }
    return 1;
}

/* the scissor as win below; two EFB pixels more on every side: it is rounded outwards to the pixels drawn (gx_scissor.h) */
static inline void wii_xf_window(const WiiPicaState* s, int flip, float win[4])
{
    const float x0 = (float)(s->sc_x0 - 2) / 320.0f - 1.0f, x1 = (float)(s->sc_x1 + 2) / 320.0f - 1.0f;
    const float up = 1.0f - (float)(s->sc_y0 - 2) / 264.0f, down = 1.0f - (float)(s->sc_y1 + 2) / 264.0f;
    const float y0 = flip ? -up : down, y1 = flip ? -down : up;
    win[0] = x0 > -1.0f ? x0 : -1.0f; win[1] = x1 < 1.0f ? x1 : 1.0f; win[2] = y0 > -1.0f ? y0 : -1.0f; win[3] = y1 < 1.0f ? y1 : 1.0f;
}

/* The pieces of a run that are drawn (0: nothing of it is visible). c: raw position -> clip space (WiiXfFold c); win: the window
 * x0 x1 y0 y1 in normalised coordinates, within -1 .. 1; cull: WII_PICA_CULL_CW / CCW as seen with y upwards in that clip space. */
static inline unsigned wii_xf_chunks_visible(const WiiXfChunk* ch, unsigned nidx, const float box[6], const float c[4][4], const float win[4],
                                             unsigned cull, WiiXfPiece out[WII_XF_PIECES])
{
    const float *X = c[0], *Y = c[1], *Z = c[2], *W = c[3];
    int32_t pl[6][4]; uint8_t at[6][3];
    unsigned np = 0;
    for (int i = 0; i < 6; i++) {
        float f[4];
        for (int k = 0; k < 4; k++)
            f[k] = i == 0 ? X[k] - win[0] * W[k] : i == 1 ? win[1] * W[k] - X[k] : i == 2 ? Y[k] - win[2] * W[k] : i == 3 ? win[3] * W[k] - Y[k] : i == 4 ? W[k] + Z[k] : -Z[k];
        float mag = fabsf(W[3]), sum = 0;                    /* what the constant is made of: it bounds its rounding */
        for (int k = 0; k < 3; k++) { mag += fabsf(f[k] * box[k]); f[3] += f[k] * box[k]; f[k] *= (box[3 + k] - box[k]) * (1.0f / 255.0f); sum += fabsf(f[k]) * 255.0f; }
        mag += fabsf(f[3]) + sum;
        if (!(mag > 0 && mag < 1e30f)) continue;             /* not a plane: nothing is outside it */
        const float s = 536870912.0f / mag;                  /* 2^29: the sums below stay within 32 bits */
        int32_t q[4], low, high;
        for (int k = 0; k < 4; k++) q[k] = (int32_t)(f[k] * s);
        low = high = q[3] + 8192;                            /* rounding, 1.5e-5 of mag: a box that just touches the edge stays */
        q[3] = high;
        for (int k = 0; k < 3; k++) { if (q[k] < 0) low += q[k] * 255; else high += q[k] * 255; }
        if (high < 0) return 0;
        if (low >= 16384) continue;                          /* the whole run is inside this side */
        for (int k = 0; k < 4; k++) pl[np][k] = q[k];
        for (int k = 0; k < 3; k++) at[np][k] = (uint8_t)(q[k] < 0 ? k : 3 + k);     /* the corner furthest inside: lo or hi */
        np++;
    }
    /* the eye: value of a triangle's plane there > 0: it is wound against the clock (determinant of its corners' x, y, w) */
    int32_t e[4] = {0, 0, 0, 0};
    int face = 0;
    if (cull == WII_PICA_CULL_CW || cull == WII_PICA_CULL_CCW) {
        const double x[4] = {X[0], X[1], X[2], X[3]}, y[4] = {Y[0], Y[1], Y[2], Y[3]}, w[4] = {W[0], W[1], W[2], W[3]};
        double v[4], r = 0, mag = 0, err = 0;
        for (int k = 0; k < 4; k++) {                        /* the 3 x 3 determinants without column k */
            const int a = k == 0, b = k < 2 ? 2 : 1, d = k < 3 ? 3 : 2;
            const double g[6] = {x[a] * y[b] * w[d], x[a] * y[d] * w[b], x[b] * y[a] * w[d], x[b] * y[d] * w[a], x[d] * y[a] * w[b], x[d] * y[b] * w[a]};
            v[k] = g[0] - g[1] - g[2] + g[3] + g[4] - g[5];
            if (k & 1) v[k] = -v[k];
            double t = 0;
            for (int i = 0; i < 6; i++) t += fabs(g[i]);
            err += k < 3 ? t : t * (fabs(box[0]) + fabs(box[1]) + fabs(box[2]) + fabs(box[3]) + fabs(box[4]) + fabs(box[5]));
        }
        for (int k = 0; k < 3; k++) { const double h = ((double)box[3 + k] - box[k]) * 0.5; r += h * h; v[k] -= (box[k] + h) * v[3]; }
        v[3] *= sqrt(r);
        for (int k = 0; k < 4; k++) mag += fabs(v[k]);
        if (mag > 0 && err < 300.0 * mag) {                  /* (else the eye is mostly rounding) */
            const double s = (cull == WII_PICA_CULL_CCW ? -8388608.0 : 8388608.0) / mag;
            for (int k = 0; k < 4; k++) e[k] = (int32_t)(v[k] * s);
            face = 1;
        }
    }
    if (!np && !face) { out[0].first = 0; out[0].n = nidx; return 1; }
    const unsigned n = wii_xf_chunk_count(nidx);
    unsigned np_out = 0, last = 0;                           /* last: behind the last visible chunk */
    for (unsigned i = 0; i < n; i++, ch++) {
        int hidden = 0;
        const uint8_t* u = ch->lo;                           /* lo, hi: six bytes in a row */
        for (unsigned p = 0; p < np && !hidden; p++) hidden = pl[p][0] * u[at[p][0]] + pl[p][1] * u[at[p][1]] + pl[p][2] * u[at[p][2]] + pl[p][3] < 0;
        if (face && !hidden) {                               /* the largest value over the planes, turned so that > 0 is what is drawn */
            int32_t v = 0;
            for (int k = 0; k < 4; k++) v += e[k] * (e[k] > 0 ? ch->nhi[k] : ch->nlo[k]);
            hidden = v < -40000;                             /* 4e-5: the matrix' rounding */
        }
        if (hidden) continue;
        if (np_out && (i - last <= WII_XF_CHUNK_GAP || np_out == WII_XF_PIECES)) out[np_out - 1].n = (i + 1) * 3 * WII_XF_CHUNK_TRIS - out[np_out - 1].first;
        else { out[np_out].first = i * 3 * WII_XF_CHUNK_TRIS; out[np_out++].n = 3 * WII_XF_CHUNK_TRIS; }
        last = i + 1;
    }
    if (np_out && out[np_out - 1].first + out[np_out - 1].n > nidx) out[np_out - 1].n = nidx - out[np_out - 1].first;
    return np_out;
}
#endif
