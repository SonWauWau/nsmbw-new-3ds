/* wii_gx_soft.c - host software model of the PICA pipeline (see wii_gx_soft.h). */
#include "wii_gx_soft.h"
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static void fetch(const WiiPicaStage* s, int alpha, int j, const float prim[4], const float tex[WII_PICA_TEXUNITS][4],
                  const float prev[4], const float buf[4], float out[4])
{
    const uint8_t src = alpha ? s->src_a[j] : s->src_rgb[j];
    float in[4];
    switch (src) {
    case PICA_SRC_PRIMARY: memcpy(in, prim, sizeof in); break;
    case PICA_SRC_TEX0: case PICA_SRC_TEX1: case PICA_SRC_TEX2: memcpy(in, tex[src - PICA_SRC_TEX0], sizeof in); break;
    case PICA_SRC_CONSTANT: for (int k = 0; k < 4; k++) in[k] = s->konst[k] / 255.0f; break;
    case PICA_SRC_PREVIOUS_BUFFER: memcpy(in, buf, sizeof in); break;
    default: memcpy(in, prev, sizeof in); break;
    }
    if (!alpha) {
        const uint8_t op = s->op_rgb[j];
        const int neg = op & 1, base = op & ~1;
        float v[3];
        if (base == PICA_OPC_COLOR) { v[0] = in[0]; v[1] = in[1]; v[2] = in[2]; }
        else if (base == PICA_OPC_ALPHA) v[0] = v[1] = v[2] = in[3];
        else if (base == PICA_OPC_R) v[0] = v[1] = v[2] = in[0];
        else if (base == PICA_OPC_G) v[0] = v[1] = v[2] = in[1];
        else v[0] = v[1] = v[2] = in[2];
        for (int k = 0; k < 3; k++) out[k] = neg ? 1.0f - v[k] : v[k];
    } else {
        const uint8_t op = s->op_a[j];
        const int neg = op & 1, base = op & ~1;
        const float v = base == PICA_OPA_ALPHA ? in[3] : base == PICA_OPA_R ? in[0] : base == PICA_OPA_G ? in[1] : in[2];
        out[0] = neg ? 1.0f - v : v;
    }
}

static float apply(unsigned func, float a, float b, float c)
{
    switch (func) {
    case PICA_REPLACE: return a;
    case PICA_MODULATE: return a * b;
    case PICA_ADD: return fminf(a + b, 1.0f);
    case PICA_ADD_SIGNED: return a + b - 0.5f;
    case PICA_INTERPOLATE: return a * c + b * (1.0f - c);
    case PICA_SUBTRACT: return fmaxf(a - b, 0.0f);
    case PICA_MULTIPLY_ADD: return a * b + c;
    case PICA_ADD_MULTIPLY: return fminf(a + b, 1.0f) * c;
    default: return a;
    }
}

void wii_gx_soft_combine(const WiiPicaState* st, const float prim[4], const float tex[WII_PICA_TEXUNITS][4], float out[4])
{
    /* combiner buffer, from memory of Citra's shader generator: buf = 0; next = buffer color; after each stage:
     * buf = next, then next.rgb / next.a = this stage's output if its update bit is set (stages 0..3) */
    float prev[4] = {0, 0, 0, 0}, buf[4] = {0, 0, 0, 0}, next[4];
    for (int k = 0; k < 4; k++) next[k] = st->buf_color[k] / 255.0f;
    for (int i = 0; i < st->nstages; i++) {
        const WiiPicaStage* s = &st->st[i];
        float a[3][4], al[3][4];
        for (int j = 0; j < 3; j++) { fetch(s, 0, j, prim, tex, prev, buf, a[j]); fetch(s, 1, j, prim, tex, prev, buf, al[j]); }
        float res[4];
        const float sc = (float)(1 << s->scale_rgb), sa = (float)(1 << s->scale_a);
        for (int k = 0; k < 3; k++) res[k] = clamp01(apply(s->func_rgb, a[0][k], a[1][k], a[2][k]) * sc);
        res[3] = clamp01(apply(s->func_a, al[0][0], al[1][0], al[2][0]) * sa);
        memcpy(prev, res, sizeof prev);
        memcpy(buf, next, sizeof buf);
        if (i < 4 && (st->buf_upd_rgb >> i) & 1) memcpy(next, res, 3 * sizeof(float));
        if (i < 4 && (st->buf_upd_a >> i) & 1) next[3] = res[3];
    }
    memcpy(out, prev, 4 * sizeof(float));
}

/* ---------------------------------------------------------------- backend */
static int sb_frame_begin(void* u)
{
    WiiGxSoft* s = (WiiGxSoft*)u;
    return s->target == WII_GX_SOFT_ALL || ((int64_t)s->copies <= s->target && (int64_t)s->copies >= s->target - s->before);
}

static void sample(const WiiPicaTexUnit* tu, float sx, float ty, float out[4])
{
    const WiiGxTex* t = tu->tex;
    if (!t || !t->data) { out[0] = out[1] = out[2] = out[3] = 1.0f; return; }
    long x = (long)floorf(sx * (float)t->w), y = (long)floorf(ty * (float)t->h);
    const long W = (long)t->w, H = (long)t->h;
    #define WRAP(i, n, m) ((m) == PICA_WRAP_REPEAT ? (((i) % (n)) + (n)) % (n) : \
                           (m) == PICA_WRAP_MIRROR ? ({ long q_ = (((i) % (2 * (n))) + 2 * (n)) % (2 * (n)); q_ < (n) ? q_ : 2 * (n) - 1 - q_; }) : \
                           ((i) < 0 ? 0 : (i) >= (n) ? (n) - 1 : (i)))
    x = WRAP(x, W, tu->wrap_s); y = WRAP(y, H, tu->wrap_t);
    #undef WRAP
    uint8_t p[4];
    wii_gx_texel(t, (unsigned)x, (unsigned)y, p);  /* as the PICA reads the texture's format */
    out[0] = p[0] / 255.0f; out[1] = p[1] / 255.0f; out[2] = p[2] / 255.0f; out[3] = p[3] / 255.0f;
}

typedef struct { float p[4]; float c[4]; float t[WII_PICA_TEXUNITS][2]; } CV;

static void lerp_cv(const CV* a, const CV* b, float t, CV* o)
{
    for (int k = 0; k < 4; k++) { o->p[k] = a->p[k] + (b->p[k] - a->p[k]) * t; o->c[k] = a->c[k] + (b->c[k] - a->c[k]) * t; }
    for (int u = 0; u < WII_PICA_TEXUNITS; u++) for (int k = 0; k < 2; k++) o->t[u][k] = a->t[u][k] + (b->t[u][k] - a->t[u][k]) * t;
}

/* clip polygon against plane dot(p, pl) >= 0 */
static int clip_poly(CV* in, int n, CV* out, const float pl[4])
{
    int m = 0;
    for (int i = 0; i < n; i++) {
        const CV* a = &in[i]; const CV* b = &in[(i + 1) % n];
        const float da = a->p[0] * pl[0] + a->p[1] * pl[1] + a->p[2] * pl[2] + a->p[3] * pl[3];
        const float db = b->p[0] * pl[0] + b->p[1] * pl[1] + b->p[2] * pl[2] + b->p[3] * pl[3];
        if (da >= 0) out[m++] = *a;
        if ((da >= 0) != (db >= 0)) lerp_cv(a, b, da / (da - db), &out[m++]);
    }
    return m;
}

static float blend_factor(unsigned f, const float src[4], const float dst[4], int k)
{
    switch (f) {
    case PICA_BF_ZERO: return 0;
    case PICA_BF_ONE: return 1;
    case PICA_BF_SRC_COLOR: return src[k];
    case PICA_BF_1M_SRC_COLOR: return 1 - src[k];
    case PICA_BF_DST_COLOR: return dst[k];
    case PICA_BF_1M_DST_COLOR: return 1 - dst[k];
    case PICA_BF_SRC_ALPHA: return src[3];
    case PICA_BF_1M_SRC_ALPHA: return 1 - src[3];
    case PICA_BF_DST_ALPHA: return dst[3];
    case PICA_BF_1M_DST_ALPHA: return 1 - dst[3];
    default: return 0;
    }
}

static int test(unsigned f, uint32_t a, uint32_t b)
{
    switch (f) {
    case PICA_NEVER: return 0; case PICA_ALWAYS: return 1; case PICA_EQUAL: return a == b; case PICA_NOTEQUAL: return a != b;
    case PICA_LESS: return a < b; case PICA_LEQUAL: return a <= b; case PICA_GREATER: return a > b; default: return a >= b;
    }
}

static void raster_tri(WiiGxSoft* s, const WiiPicaState* st, const CV* v)
{
    const int W = WII_GX_SOFT_EFB_W, H = WII_GX_SOFT_EFB_H;    /* raster the whole EFB, NDC = the XFB rectangle */
    float sx[3], sy[3], sz[3], iw[3];
    for (int i = 0; i < 3; i++) {
        iw[i] = 1.0f / v[i].p[3];
        sx[i] = (float)s->rect_x + (v[i].p[0] * iw[i] + 1.0f) * 0.5f * (float)s->w;
        sy[i] = (float)s->rect_y + (1.0f - v[i].p[1] * iw[i]) * 0.5f * (float)s->h;
        sz[i] = -v[i].p[2] * iw[i];
    }
    const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
    if (fabsf(area) < 1e-9f || (st->cull && (st->cull == WII_PICA_CULL_ALL || (area > 0) == (st->cull == WII_PICA_CULL_CW)))) return;       /* y goes down: > 0 is clockwise */
    int x0 = (int)floorf(fminf(sx[0], fminf(sx[1], sx[2]))), x1 = (int)ceilf(fmaxf(sx[0], fmaxf(sx[1], sx[2])));
    int y0 = (int)floorf(fminf(sy[0], fminf(sy[1], sy[2]))), y1 = (int)ceilf(fmaxf(sy[0], fmaxf(sy[1], sy[2])));
    const int scx0 = st->sc_x0, scy0 = st->sc_y0, scx1 = st->sc_x1, scy1 = st->sc_y1;
    x0 = x0 < 0 ? 0 : x0; y0 = y0 < 0 ? 0 : y0; x1 = x1 > W - 1 ? W - 1 : x1; y1 = y1 > H - 1 ? H - 1 : y1;
    x0 = x0 < scx0 ? scx0 : x0; y0 = y0 < scy0 ? scy0 : y0; x1 = x1 > scx1 - 1 ? scx1 - 1 : x1; y1 = y1 > scy1 - 1 ? scy1 - 1 : y1;
    if (x0 > x1 || y0 > y1) return;
    s->tris_drawn++;
    for (int y = y0; y <= y1; y++)
    for (int x = x0; x <= x1; x++) {
        /* pixel center, nudged off exact edges so a center on an edge two triangles share is drawn once (the
         * hardware's fill rule; without it additive blends show the quad diagonals) */
        const float px = (float)x + 0.5f + 1.0f / 1024, py = (float)y + 0.5f + 1.0f / 2048;
        const float w0 = ((sx[1] - px) * (sy[2] - py) - (sx[2] - px) * (sy[1] - py)) / area;
        const float w1 = ((sx[2] - px) * (sy[0] - py) - (sx[0] - px) * (sy[2] - py)) / area;
        const float w2 = 1.0f - w0 - w1;
        if (w0 < 0 || w1 < 0 || w2 < 0) continue;
        const float z = w0 * sz[0] + w1 * sz[1] + w2 * sz[2];
        const float pq = w0 * iw[0] + w1 * iw[1] + w2 * iw[2];
        const float b0 = w0 * iw[0] / pq, b1 = w1 * iw[1] / pq, b2 = w2 * iw[2] / pq;
        float prim[4], tex[WII_PICA_TEXUNITS][4];
        for (int k = 0; k < 4; k++) prim[k] = (b0 * v[0].c[k] + b1 * v[1].c[k] + b2 * v[2].c[k]) / 255.0f;
        for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
            if (u >= st->ntex) { tex[u][0] = tex[u][1] = tex[u][2] = tex[u][3] = 0; continue; }
            const float tu = b0 * v[0].t[u][0] + b1 * v[1].t[u][0] + b2 * v[2].t[u][0];
            const float tv = b0 * v[0].t[u][1] + b1 * v[1].t[u][1] + b2 * v[2].t[u][1];
            sample(&st->tex[u], tu, tv, tex[u]);
        }
        float out[4];
        wii_gx_soft_combine(st, prim, tex, out);
        if (st->atest_on && !test(st->atest_func, (uint32_t)lrintf(out[3] * 255.0f), st->atest_ref)) continue;
        const size_t pi = (size_t)y * W + x;
        uint32_t zi = (uint32_t)lrintf(clamp01(z) * 16777215.0f);
        if (st->ztest_on) {
            if (!test(st->zfunc, zi, s->z[pi])) continue;
            if (st->zwrite) s->z[pi] = zi;
        }
        float* d = s->rgba + pi * 4;
        float res[4];
        if (st->blend_on) {
            for (int k = 0; k < 4; k++) {
                const float sf = blend_factor(st->blend_src, out, d, k), df = blend_factor(st->blend_dst, out, d, k);
                float r;
                if (st->blend_eq == PICA_BLEND_REVERSE_SUBTRACT) r = d[k] * df - out[k] * sf;
                else if (st->blend_eq == PICA_BLEND_SUBTRACT) r = out[k] * sf - d[k] * df;
                else r = out[k] * sf + d[k] * df;
                res[k] = clamp01(r);
            }
        } else memcpy(res, out, sizeof res);
        if (st->write_rgb) { d[0] = res[0]; d[1] = res[1]; d[2] = res[2]; }
        if (st->write_a) d[3] = res[3];
        if (s->owner) s->owner[pi] = s->cur_draw;
        if (s->watch && (size_t)(s->watch - 1) == pi)
            printf("watch: draw %d gives %.0f %.0f %.0f %.0f -> pixel %.0f %.0f %.0f %.0f (blend %u, z %06X)\n", (int)s->cur_draw - 1, out[0] * 255, out[1] * 255, out[2] * 255, out[3] * 255,
                   d[0] * 255, d[1] * 255, d[2] * 255, d[3] * 255, st->blend_on, (unsigned)zi);
        s->pixels++;
    }
}

static void sb_draw(void* u, const WiiPicaState* st, const WiiPicaVtx* v, unsigned nv, const uint16_t* idx, unsigned n)
{
    WiiGxSoft* s = (WiiGxSoft*)u;
    for (unsigned i = 0; i + 2 < n; i += 3) {
        CV a[12], b[12];
        int bad = 0;
        for (int k = 0; k < 3; k++) {
            if (idx[i + k] >= nv) { bad = 1; break; }
            const WiiPicaVtx* q = &v[idx[i + k]];
            memcpy(a[k].p, q->pos, sizeof a[k].p);
            for (int c = 0; c < 4; c++) a[k].c[c] = q->col[c];
            memcpy(a[k].t, q->tc, sizeof a[k].t);
        }
        if (bad) { s->bad_index++; continue; }
        static const float planes[3][4] = { {0, 0, 0, 1}, {0, 0, -1, 0}, {0, 0, 1, 1} };   /* w >= 0, z <= 0, z >= -w */
        int m = 3;
        CV* src = a; CV* dst = b;
        for (int p = 0; p < 3 && m >= 3; p++) { m = clip_poly(src, m, dst, planes[p]); CV* t = src; src = dst; dst = t; }
        int ok = 1;
        for (int k = 0; k < m; k++) if (src[k].p[3] < 1e-6f) ok = 0;
        if (!ok) continue;
        for (int k = 1; k + 1 < m; k++) { CV tri[3] = { src[0], src[k], src[k + 1] }; raster_tri(s, st, tri); }
    }
}

static void sb_copy(void* u, const WiiGxCopy* c, int frame_drawn)
{
    WiiGxSoft* s = (WiiGxSoft*)u;
    if (c->to_xfb) {
        if (((int64_t)s->copies == s->target && !s->frame) || s->target == WII_GX_SOFT_ALL) {   /* gx_render: the copied EFB rectangle */
            free(s->frame);
            s->frame = malloc((size_t)c->w * c->h * 3);
            s->frame_w = c->w; s->frame_h = c->h;
            for (int y = 0; y < c->h; y++)
            for (int x = 0; x < c->w; x++) {
                const int ex = c->x + x, ey = c->y + y;
                uint8_t* o = s->frame + ((size_t)y * c->w + x) * 3;
                if (ex >= WII_GX_SOFT_EFB_W || ey >= WII_GX_SOFT_EFB_H) { o[0] = o[1] = o[2] = 0; continue; }
                for (int k = 0; k < 3; k++) o[k] = (uint8_t)lrintf(clamp01(s->rgba[((size_t)ey * WII_GX_SOFT_EFB_W + ex) * 4 + k]) * 255.0f);
            }
            if (s->on_frame) s->on_frame(s->on_frame_user, s->frame, c->w, c->h, s->copies);
        }
        s->copies++;
        s->w = c->w; s->h = c->h; s->rect_x = c->x; s->rect_y = c->y;
    } else if (c->tex && c->tex->data && c->tex->fmt == WII_PICA_TEX_RGBA8) {
        /* EFB -> texture: RGBA as it is (gx_render: clip 0..1, half = every 2nd pixel and row); outside the EFB:
         * black, alpha 1 */
        const unsigned iw = c->tex->iw, ih = c->tex->ih, st = c->half ? 2 : 1;
        uint8_t* lin = malloc((size_t)iw * ih * 4);
        for (unsigned y = 0; y < ih; y++)
        for (unsigned x = 0; x < iw; x++) {
            const int lx = c->x + (int)(x * st), ly = c->y + (int)(y * st);
            uint8_t* o = lin + ((size_t)y * iw + x) * 4;
            if (lx < c->px || ly < c->py || lx >= c->px + c->pw || ly >= c->py + c->ph) { wii_gx_texel(c->tex, x, y, o); continue; }       /* stays */
            if (lx >= WII_GX_SOFT_EFB_W || ly >= WII_GX_SOFT_EFB_H) { o[0] = o[1] = o[2] = 0; o[3] = 255; continue; }
            const float* p = s->rgba + ((size_t)ly * WII_GX_SOFT_EFB_W + lx) * 4;
            for (int k = 0; k < 4; k++) o[k] = (uint8_t)lrintf(clamp01(p[c->fmt == 7 ? 3 : k]) * 255.0f);        /* 7: the alpha alone */
        }
        wii_gx_tile_rgba8(lin, iw, ih, c->tex->data, c->tex->w, c->tex->h);
        free(lin);
        s->efb_tex_copies++;
    }
    if (!c->is_clear && (c->clear_rgb || c->clear_a || c->clear_z)) {
        for (int y = c->cy; y < c->cy + c->ch; y++)
        for (int x = c->cx; x < c->cx + c->cw; x++) {
            if (x >= WII_GX_SOFT_EFB_W || y >= WII_GX_SOFT_EFB_H) continue;
            float* d = s->rgba + ((size_t)y * WII_GX_SOFT_EFB_W + x) * 4;
            if (c->clear_rgb) for (int k = 0; k < 3; k++) d[k] = c->clear_rgba[k] / 255.0f;
            if (c->clear_a) d[3] = c->clear_rgba[3] / 255.0f;
            if (c->clear_z) s->z[(size_t)y * WII_GX_SOFT_EFB_W + x] = c->clear_zval;
        }
    }
    (void)frame_drawn;
}

static void* sb_tex_alloc(void* u, unsigned w, unsigned h, unsigned fmt, uint8_t** data)
{ (void)u; *data = malloc(wii_gx_pica_bytes(fmt, w, h)); return *data; }
static void sb_tex_free(void* u, void* h) { (void)u; free(h); }

void wii_gx_soft_init(WiiGxSoft* s, int64_t target)
{
    memset(s, 0, sizeof *s);
    s->w = 640; s->h = 456; s->target = target;
    const size_t n = (size_t)WII_GX_SOFT_EFB_W * WII_GX_SOFT_EFB_H;
    s->rgba = malloc(n * 4 * sizeof(float));
    s->z = malloc(n * sizeof(uint32_t));
    for (size_t i = 0; i < n; i++) { s->rgba[i * 4] = s->rgba[i * 4 + 1] = s->rgba[i * 4 + 2] = 0; s->rgba[i * 4 + 3] = 1; s->z[i] = 0xFFFFFF; }
}

void wii_gx_soft_free(WiiGxSoft* s) { free(s->rgba); free(s->z); free(s->frame); memset(s, 0, sizeof *s); }

void wii_gx_soft_backend(WiiGxSoft* s, WiiGxBackend* be)
{
    memset(be, 0, sizeof *be);
    be->user = s;
    be->frame_begin = sb_frame_begin;
    be->draw = sb_draw;
    be->copy = sb_copy;
    be->tex_alloc = sb_tex_alloc;
    be->tex_free = sb_tex_free;
}
