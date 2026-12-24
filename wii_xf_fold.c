/* wii_xf_fold.c - see wii_xf_fold.h */
#include "wii_xf_fold.h"
#include <math.h>
#include <string.h>

int wii_xf_fold_why;
#define REFUSE(w) do { wii_xf_fold_why = (w); return f->kind = WII_XF_GENERAL; } while (0)

/* row m scaled per source component; [3]: the offsets and the translation */
static inline void src_row(const float* m, const float* s, const float* o, float r[4])
{
    r[0] = m[0] * s[0]; r[1] = m[1] * s[1]; r[2] = m[2] * s[2];
    r[3] = m[0] * o[0] + m[1] * o[1] + m[2] * o[2] + m[3] * o[3];
}

/* > 0: the 3 rows are a rotation x scale without a translation, this is 1 / scale */
static float inv_scale(const float* a)
{
    const float *b = a + 4, *e = a + 8;
    const float l = a[0] * a[0] + a[1] * a[1] + a[2] * a[2], lb = b[0] * b[0] + b[1] * b[1] + b[2] * b[2], le = e[0] * e[0] + e[1] * e[1] + e[2] * e[2];
    const float ab = a[0] * b[0] + a[1] * b[1] + a[2] * b[2], ae = a[0] * e[0] + a[1] * e[1] + a[2] * e[2], be = b[0] * e[0] + b[1] * e[1] + b[2] * e[2];
    const float tol = WII_XF_FOLD_ORTHO * l;
    if (!(l > 1e-12f && l < 1e12f) || !(fabsf(lb - l) <= tol && fabsf(le - l) <= tol && fabsf(ab) <= tol && fabsf(ae) <= tol && fabsf(be) <= tol)) return 0.0f;
    if (!(a[3] * a[3] + b[3] * b[3] + e[3] * e[3] <= 1e-6f * l)) return 0.0f;
    return 1.0f / sqrtf(l);
}

/* units a and b read the same source */
static int same_source(const WiiGxXf* x, int a, int b)
{
    const WiiGxXfInput *p = &x->in[WII_GX_XF_SRC0 + a], *q = &x->in[WII_GX_XF_SRC0 + b];
    const int twins = p->cnt && (p->twin ? p->twin - 1 : WII_GX_XF_SRC0 + a) == (q->twin ? q->twin - 1 : WII_GX_XF_SRC0 + b);
    if (!twins && (p->cnt != q->cnt || (p->cnt ? p->off != q->off || p->fmt != q->fmt || p->stride != q->stride : memcmp(p->fixed, q->fixed, sizeof p->fixed) != 0))) return 0;
    return !memcmp(x->us[a], x->us[b], sizeof x->us[0]) && !memcmp(x->uo[a], x->uo[b], sizeof x->uo[0]);
}

int wii_xf_fold(const WiiGxXf* x, const float clip[4][4], WiiXfFold* f)
{
    const int skin = x->in[WII_GX_XF_IDX].cnt != 0;
    const float* id = x->in[WII_GX_XF_IDX].fixed;
    float (*const c)[4] = f->c;
    /* colour: (v * csel + cmat) * (v * casel + cacst) */
    for (int k = 0; k < 4; k++) {
        const float s = x->csel[k], t = x->casel[k], add = x->cmat[k] * x->cacst[k];
        if (s != 0.0f && t != 0.0f) REFUSE(WII_XF_WHY_COLOUR);
        c[4][k] = (s * x->cacst[k] + t * x->cmat[k]) * (1.0f / 255.0f);
        c[5][k] = (s == 0.0f && t == 0.0f ? floorf(add + 0.5f) : add) * (1.0f / 255.0f);
    }
    /* the units that normalise: which way */
    float n[WII_PICA_TEXUNITS] = {1.0f, 1.0f, 1.0f};
    int first = -1, rot = !skin && x->nrm_unit;
    unsigned norm = 0;
    for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
        if (!x->u_on[u] || !x->u_dual[u] || !x->u_norm[u]) continue;
        if (!x->u_stq[u]) REFUSE(WII_XF_WHY_NORMALS);
        norm |= 1u << u;
        if (first < 0) first = u;
        else if (rot) rot = same_source(x, first, u);     /* nrm_unit was found out for one array */
        if (rot) { n[u] = inv_scale(x->xfm + 4 * (int)id[1 + u]); rot = n[u] > 0.0f; }
    }
    const int kind = skin ? WII_XF_SKIN : norm && !rot ? WII_XF_NORMAL : WII_XF_FAST;
    if (kind == WII_XF_FAST) norm = 0;
    f->norm = norm;
    f->n = kind == WII_XF_FAST ? 12 : 15;
    if (norm) {                                      /* one normal for all of them */
        for (int u = first + 1; u < WII_PICA_TEXUNITS; u++) {
            if (!(norm >> u & 1)) continue;
            if (!same_source(x, first, u)) REFUSE(WII_XF_WHY_NORMALS);
            if (skin ? !x->nrm_same : id[1 + u] != id[1 + first] && memcmp(x->xfm + 4 * (int)id[1 + u], x->xfm + 4 * (int)id[1 + first], 48)) REFUSE(WII_XF_WHY_NORMALS);
        }
        if (!skin) for (int i = 0; i < 3; i++) src_row(x->xfm + 4 * ((int)id[1 + first] + i), x->us[first], x->uo[first], c[12 + i]);
    }
    if (skin) {
        static const float o[4] = {0, 0, 0, 1};
        if (norm && memcmp(x->uo[first], o, sizeof o)) REFUSE(WII_XF_WHY_SOURCE);
        for (int k = 0; k < 4; k++) { c[12][k] = k < 3 ? x->pscale[k] : 0.0f; c[13][k] = norm && k < 3 ? x->us[first][k] : 0.0f; c[14][k] = k == first ? 1.0f : 0.0f; }
    }
    /* texcoords */
    for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
        float *c0 = c[6 + 2 * u], *c1 = c[7 + 2 * u];
        if (!x->u_on[u]) { memset(c0, 0, 32); continue; }
        if (x->us[u][3] != 0.0f) REFUSE(WII_XF_WHY_SOURCE);          /* w of the source counts: not what the short paths take */
        const float (*p)[4] = (const float (*)[4])x->up[u];
        float r[3][4];
        if (norm >> u & 1) memcpy(r, p, sizeof r);
        else {
            if (skin && x->idx_vtx >> (1 + u) & 1) REFUSE(WII_XF_WHY_ROWS);
            const float* m = x->xfm + 4 * (int)id[1 + u];
            src_row(m, x->us[u], x->uo[u], r[0]); src_row(m + 4, x->us[u], x->uo[u], r[1]);
            if (x->u_stq[u]) src_row(m + 8, x->us[u], x->uo[u], r[2]); else { r[2][0] = r[2][1] = r[2][2] = 0.0f; r[2][3] = 1.0f; }
            if (x->u_dual[u]) {
                float q[3][4];
                for (int i = 0; i < 3; i++) {
                    const float p0 = p[i][0] * n[u], p1 = p[i][1] * n[u], p2 = p[i][2] * n[u];
                    for (int k = 0; k < 4; k++) q[i][k] = p0 * r[0][k] + p1 * r[1][k] + p2 * r[2][k];
                    q[i][3] += p[i][3];
                }
                memcpy(r, q, sizeof r);
            }
        }
        if (r[2][0] != 0.0f || r[2][1] != 0.0f || r[2][2] != 0.0f) REFUSE(WII_XF_WHY_Q);
        const float iq = fabsf(r[2][3]) > 1e-9f ? 1.0f / r[2][3] : 1e9f;          /* as the general path */
        const float k0 = x->uk[u][0] * iq, k1 = x->uk[u][1] * iq;
        for (int k = 0; k < 4; k++) { c0[k] = r[0][k] * k0; c1[k] = r[1][k] * k1; }
    }
    f->kind = kind; wii_xf_fold_why = WII_XF_WHY_NONE;
    if (skin) { memcpy(c[0], clip, 64); return kind; }
    /* position: clip * (matrix, 0 0 0 1) * pscale. Most of clip is zero: x takes no y, y no x, z and w neither */
    const float *m = x->xfm + 4 * (int)id[0], *ps = x->pscale;
    for (int i = 0; i < 4; i++) {
        const float *t = clip[i];
        float *o = c[i];
        for (int k = 0; k < 4; k++) {
            float v = t[2] * m[8 + k];
            if (t[0] != 0.0f) v += t[0] * m[k];
            if (t[1] != 0.0f) v += t[1] * m[4 + k];
            o[k] = v;
        }
        o[0] *= ps[0]; o[1] *= ps[1]; o[2] *= ps[2]; o[3] += t[3];
    }
    return kind;
}

uint16_t wii_xf_fold_bools(const WiiXfFold* f, const WiiGxXfLoc* loc, uint16_t b)
{
    const unsigned fast = 1u << loc->b_fast, xf = 1u << loc->b_xf, skin = 1u << loc->b_skin;
    if (f->kind == WII_XF_FAST) return (uint16_t)(b | fast | xf);
    unsigned v = (b & ~(xf | skin)) | fast | (f->kind == WII_XF_SKIN ? skin : 0u);
    for (int u = 0; u < WII_PICA_TEXUNITS; u++) v = (v & ~(1u << loc->b_norm[u])) | (f->norm >> u & 1u) << loc->b_norm[u];
    return (uint16_t)v;
}

/* the largest value of a x + b y + c z + d over the box with the middle m and half its size h */
static inline float reach(float a, float b, float c, float d, const float m[3], const float h[3])
{
    return a * m[0] + b * m[1] + c * m[2] + d + fabsf(a) * h[0] + fabsf(b) * h[1] + fabsf(c) * h[2];
}

int wii_xf_box_outside(const float c[4][4], const float b[6])
{
    const float m[3] = {(b[0] + b[3]) * 0.5f, (b[1] + b[4]) * 0.5f, (b[2] + b[5]) * 0.5f}, h[3] = {b[3] - m[0], b[4] - m[1], b[5] - m[2]};
    const float *w = c[3], *z = c[2];
    const float slack = -1e-5f * (fabsf(w[3]) + 1.0f);       /* rounding: a box that just touches the edge stays */
    for (int k = 0; k < 2; k++) {                            /* w + x, w - x, w + y, w - y: below 0 = outside that side */
        const float* r = c[k];
        if (reach(w[0] + r[0], w[1] + r[1], w[2] + r[2], w[3] + r[3], m, h) < slack || reach(w[0] - r[0], w[1] - r[1], w[2] - r[2], w[3] - r[3], m, h) < slack) return 1;
    }
    return reach(w[0] + z[0], w[1] + z[1], w[2] + z[2], w[3] + z[3], m, h) < slack || reach(-z[0], -z[1], -z[2], -z[3], m, h) < slack;
}
