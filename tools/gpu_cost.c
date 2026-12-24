/*
 * gpu_cost - what one frame costs the PICA, counted from a gx_replay --gpu-trace file (host only, private game data).
 *   gpu_cost FRAME.trc [--size WxH] [--draws] [--ppm OUT]
 * The EFB (640x528) is drawn into a WxH render target (default 512x512, as gx_citro.c up to CIA 38). Counted per frame:
 *   vertices and vertex shader instructions (gx_xf.v.pica as run by the host model), shader runs with a post-transform cache of
 *   N entries (FIFO; the size of the real one is not known), triangles, fragments made by the rasterizer, those the alpha and
 *   depth tests reject, blended ones, texels per fragment (minification: > 1 means the texture cache misses), and the fragments
 *   of the clears, EFB copies and the picture on the screen.
 * This counts work. It does not know what the hardware needs for each kind (HANDOFF.md, hardware run 8, has measured times).
 */
#include "gpu_trace.h"
#include "../wii_gx_soft.h"
#include "../3ds/launcher/source/gx_copysize.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint32_t id, w, h, iw, ih, fmt, bytes; const uint8_t* d; uint8_t* a; } Tex;
static Tex g_tex[8192];
static unsigned g_ntex;
static int W = 512, H = 512;
static float* g_z;                                 /* 24-bit depth as float 0..1 */
static uint8_t* g_rgb;
static int g_draws;

/* The texture cache: nothing about it is published. Modelled as --cache BYTES,LINE,WAYS (LINE: texels a side of the square that one miss
 * loads, 4 or 8), LRU, emptied with every draw that binds other textures (citro3d clears it at a bind). Pixels come in blocks of 8 x 8 as the target is stored.
 * Measured on the 2DS (CIA 44, gx_bench.h): a 64 x 64 RGB8 texture drawn 8 times smaller: 97 ns a pixel, 5 ns with no miss. --mips 0|1|2: smaller levels never / where
 * wii_gx.c allows them (small) / everywhere; the level is the PICA's: log2 of the texels a pixel, rounded down */
static unsigned c_bytes = 4096, c_line = 4, c_ways = 4;
static int c_mips = 1;
static double c_bias = 0;                          /* --bias B: added to the level */
static struct { uint64_t tag; uint32_t at; } c_set[4096];
static uint32_t c_now; static unsigned c_sets;
static void cache_clear(void) { memset(c_set, 0, sizeof c_set); }
static int cache_miss(uint64_t tag)
{
    const unsigned set = (unsigned)((tag * 0x9E3779B97F4A7C15ull) >> 40) % c_sets;
    unsigned old = 0;
    for (unsigned w = 0; w < c_ways; w++) { if (c_set[set * c_ways + w].tag == tag) { c_set[set * c_ways + w].at = ++c_now; return 0; } if (c_set[set * c_ways + w].at < c_set[set * c_ways + old].at) old = w; }
    c_set[set * c_ways + old].tag = tag; c_set[set * c_ways + old].at = ++c_now; return 1;
}
typedef struct {
    unsigned long long draws, nv, ni, instr, tri, tri_on, tri_back, frag, frag_atest, frag_ztest, frag_out, frag_blend, frag_zw, frag_noz,
        texel_far, miss, miss_px, frag_tex[4], clear, copy, present, copies, run[4], big;
    double lodsum;
} Cost;
static Cost T;

static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static int test(unsigned f, float a, float b)
{
    switch (f) {
    case PICA_NEVER: return 0; case PICA_ALWAYS: return 1; case PICA_EQUAL: return a == b; case PICA_NOTEQUAL: return a != b;
    case PICA_LESS: return a < b; case PICA_LEQUAL: return a <= b; case PICA_GREATER: return a > b; default: return a >= b;
    }
}
static void sample(const Tex* t, const WiiPicaTexUnit* u, float s, float v, float out[4])
{
    if (!t) { out[0] = out[1] = out[2] = out[3] = 1; return; }
    int c[2] = { (int)floorf(s * (float)t->w), (int)floorf(v * (float)t->h) };
    const int n[2] = { (int)t->w, (int)t->h }; const uint8_t wr[2] = { u->wrap_s, u->wrap_t };
    for (int k = 0; k < 2; k++) {
        if (wr[k] == PICA_WRAP_REPEAT) c[k] = ((c[k] % n[k]) + n[k]) % n[k];
        else if (wr[k] == PICA_WRAP_MIRROR) { const int m = 2 * n[k]; int q = ((c[k] % m) + m) % m; c[k] = q < n[k] ? q : m - 1 - q; }
        else c[k] = c[k] < 0 ? 0 : c[k] >= n[k] ? n[k] - 1 : c[k];
    }
    const uint8_t* p = t->a + 4 * ((size_t)c[1] * t->w + (size_t)c[0]);
    for (int k = 0; k < 4; k++) out[k] = p[k] / 255.0f;
}
typedef struct { float p[4], c[4], t[WII_PICA_TEXUNITS][2]; } CV;
static int clip_poly(const CV* in, int n, CV* out, const float pl[4])
{
    int m = 0;
    for (int i = 0; i < n; i++) {
        const CV *a = &in[i], *b = &in[(i + 1) % n];
        const float da = a->p[0] * pl[0] + a->p[1] * pl[1] + a->p[2] * pl[2] + a->p[3] * pl[3], db = b->p[0] * pl[0] + b->p[1] * pl[1] + b->p[2] * pl[2] + b->p[3] * pl[3];
        if (da >= 0) out[m++] = *a;
        if ((da >= 0) != (db >= 0)) {
            const float t = da / (da - db); CV* o = &out[m++];
            const float *x = (const float*)a, *y = (const float*)b; float* z = (float*)o;
            for (unsigned k = 0; k < sizeof(CV) / 4; k++) z[k] = x[k] + (y[k] - x[k]) * t;
        }
    }
    return m;
}
static double lod_of(const Tex* t, const CV* v, float area, const float sx[3], const float sy[3], const float iw[3], int u)
{   /* texels per pixel along the worse axis at the triangle (perspective ignored: linear in screen space from the vertices) */
    if (!t || area == 0) return 0;
    (void)iw;
    double m = 0;
    for (int k = 0; k < 2; k++) {
        const double a0 = v[0].t[u][k] * (k ? t->h : t->w), a1 = v[1].t[u][k] * (k ? t->h : t->w), a2 = v[2].t[u][k] * (k ? t->h : t->w);
        const double dx = ((a1 - a0) * (sy[2] - sy[0]) - (a2 - a0) * (sy[1] - sy[0])) / area, dy = ((a2 - a0) * (sx[1] - sx[0]) - (a1 - a0) * (sx[2] - sx[0])) / area;
        m = fmax(m, fmax(fabs(dx), fabs(dy)));
    }
    return m;
}
static void raster(const GpuTraceDraw* d, const Tex* const tx[3], const CV* v, Cost* c)
{
    const WiiPicaState* st = &d->st;
    const float fx = (float)W / 640.0f, fy = (float)H / 528.0f;
    float sx[3], sy[3], sz[3], iw[3];
    for (int i = 0; i < 3; i++) {
        iw[i] = 1.0f / v[i].p[3];
        sx[i] = fx * ((float)d->rect[0] + (v[i].p[0] * iw[i] + 1.0f) * 0.5f * (float)d->rect[2]);
        sy[i] = fy * ((float)d->rect[1] + (1.0f - v[i].p[1] * iw[i]) * 0.5f * (float)d->rect[3]);
        sz[i] = -v[i].p[2] * iw[i];
    }
    const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
    if (fabsf(area) < 1e-9f || (st->cull && (st->cull == WII_PICA_CULL_ALL || (area > 0) == (st->cull == WII_PICA_CULL_CW)))) return;
    int x0 = (int)floorf(fminf(sx[0], fminf(sx[1], sx[2]))), x1 = (int)ceilf(fmaxf(sx[0], fmaxf(sx[1], sx[2])));
    int y0 = (int)floorf(fminf(sy[0], fminf(sy[1], sy[2]))), y1 = (int)ceilf(fmaxf(sy[0], fmaxf(sy[1], sy[2])));
    x0 = x0 < 0 ? 0 : x0; y0 = y0 < 0 ? 0 : y0; x1 = x1 > W - 1 ? W - 1 : x1; y1 = y1 > H - 1 ? H - 1 : y1;
    if (x0 > x1 || y0 > y1) return;                /* no scissor: gx_citro.c has none */
    c->tri_on++; c->tri_back += area < 0;
    double lod = 0;
    for (int u = 0; u < st->ntex; u++) lod = fmax(lod, lod_of(tx[u], v, area, sx, sy, iw, u));
    int lev[3] = {0, 0, 0};
    for (int u = 0; u < st->ntex; u++) if (tx[u] && (c_mips == 2 || (c_mips == 1 && st->tex[u].small))) {
        const double l = lod_of(tx[u], v, area, sx, sy, iw, u); const int most = (int)wii_gx_mip_levels(tx[u]->w, tx[u]->h);
        lev[u] = l > 0 ? (int)floor(log2(l) + c_bias) : 0; if (lev[u] < 0) lev[u] = 0; if (lev[u] > most) lev[u] = most;
    }
    for (int by = y0 & ~7; by <= y1; by += 8) for (int bx = x0 & ~7; bx <= x1; bx += 8)
    for (int y = by < y0 ? y0 : by; y <= y1 && y < by + 8; y++)
    for (int x = bx < x0 ? x0 : bx; x <= x1 && x < bx + 8; x++) {
        const float px = (float)x + 0.5f + 1.0f / 1024, py = (float)y + 0.5f + 1.0f / 2048;
        const float w0 = ((sx[1] - px) * (sy[2] - py) - (sx[2] - px) * (sy[1] - py)) / area, w1 = ((sx[2] - px) * (sy[0] - py) - (sx[0] - px) * (sy[2] - py)) / area, w2 = 1.0f - w0 - w1;
        if (w0 < 0 || w1 < 0 || w2 < 0) continue;
        c->frag++; c->frag_tex[st->ntex]++; c->lodsum += lod; c->texel_far += lod > 1.5;
        const float z = clamp01(w0 * sz[0] + w1 * sz[1] + w2 * sz[2]), pq = w0 * iw[0] + w1 * iw[1] + w2 * iw[2];
        const float b0 = w0 * iw[0] / pq, b1 = w1 * iw[1] / pq, b2 = w2 * iw[2] / pq;
        float prim[4], tex[WII_PICA_TEXUNITS][4] = {{0}}, out[4];
        for (int k = 0; k < 4; k++) prim[k] = (b0 * v[0].c[k] + b1 * v[1].c[k] + b2 * v[2].c[k]) / 255.0f;
        unsigned miss = 0;
        for (int u = 0; u < st->ntex; u++) if (tx[u]) {
            const float q[2] = {b0 * v[0].t[u][0] + b1 * v[1].t[u][0] + b2 * v[2].t[u][0], b0 * v[0].t[u][1] + b1 * v[1].t[u][1] + b2 * v[2].t[u][1]};
            const int tw = (int)tx[u]->w >> lev[u], th = (int)tx[u]->h >> lev[u], L = (int)c_line;
            int cx[2], cy[2];
            for (int k = 0; k < 2; k++) {                /* the linear filter's two columns and rows */
                cx[k] = (int)floorf(q[0] * (float)tw + (k ? 0.5f : -0.5f)); cy[k] = (int)floorf(q[1] * (float)th + (k ? 0.5f : -0.5f));
                if (st->tex[u].wrap_s == PICA_WRAP_REPEAT) cx[k] = ((cx[k] % tw) + tw) % tw; else if (st->tex[u].wrap_s == PICA_WRAP_MIRROR) { const int m = 2 * tw, z = ((cx[k] % m) + m) % m; cx[k] = z < tw ? z : m - 1 - z; } else cx[k] = cx[k] < 0 ? 0 : cx[k] >= tw ? tw - 1 : cx[k];
                if (st->tex[u].wrap_t == PICA_WRAP_REPEAT) cy[k] = ((cy[k] % th) + th) % th; else if (st->tex[u].wrap_t == PICA_WRAP_MIRROR) { const int m = 2 * th, z = ((cy[k] % m) + m) % m; cy[k] = z < th ? z : m - 1 - z; } else cy[k] = cy[k] < 0 ? 0 : cy[k] >= th ? th - 1 : cy[k];
            }
            uint64_t seen[4]; int ns = 0;
            for (int k = 0; k < 4; k++) {
                const uint64_t tag = 1 | (uint64_t)tx[u]->id << 40 | (uint64_t)lev[u] << 36 | (uint64_t)(cy[k >> 1] / L) << 18 | (uint64_t)(cx[k & 1] / L) << 2;
                int dup = 0; for (int j = 0; j < ns; j++) dup |= seen[j] == tag;
                if (!dup) { seen[ns++] = tag; miss += (unsigned)cache_miss(tag); }
            }
        }
        c->miss += miss; c->miss_px += miss != 0;
        for (int u = 0; u < st->ntex; u++) sample(tx[u], &st->tex[u], b0 * v[0].t[u][0] + b1 * v[1].t[u][0] + b2 * v[2].t[u][0], b0 * v[0].t[u][1] + b1 * v[1].t[u][1] + b2 * v[2].t[u][1], tex[u]);
        wii_gx_soft_combine(st, prim, tex, out);
        if (st->atest_on && !test(st->atest_func, (float)lrintf(out[3] * 255.0f), (float)st->atest_ref)) { c->frag_atest++; continue; }
        float* zp = &g_z[(size_t)y * W + x];
        if (st->ztest_on && !test(st->zfunc, z, *zp)) { c->frag_ztest++; continue; }
        if (st->zwrite) { *zp = z; c->frag_zw++; }
        if (!st->ztest_on && !st->zwrite) c->frag_noz++;
        c->frag_out++; c->frag_blend += st->blend_on != 0;
        uint8_t* q = g_rgb + 3 * ((size_t)y * W + x);
        for (int k = 0; k < 3 && st->write_rgb; k++) {
            float s = out[k], dst = q[k] / 255.0f, r = s;
            if (st->blend_on) {                    /* near enough for a look: the usual factors only */
                const float sa = out[3], sf = st->blend_src == PICA_BF_SRC_ALPHA ? sa : st->blend_src == PICA_BF_ONE ? 1 : st->blend_src == PICA_BF_ZERO ? 0 : st->blend_src == PICA_BF_DST_COLOR ? dst : sa;
                const float df = st->blend_dst == PICA_BF_1M_SRC_ALPHA ? 1 - sa : st->blend_dst == PICA_BF_ONE ? 1 : st->blend_dst == PICA_BF_ZERO ? 0 : st->blend_dst == PICA_BF_SRC_COLOR ? s : 1 - sa;
                r = clamp01(s * sf + dst * df);
            }
            q[k] = (uint8_t)lrintf(r * 255.0f);
        }
    }
}
static const Tex* tex_by_id(uint32_t id) { for (unsigned i = g_ntex; id && i--;) if (g_tex[i].id == id) return &g_tex[i]; return NULL; }
static void draw(const GpuTraceDraw* d, const WiiPicaVtx* v, const uint16_t* idx, unsigned n)
{
    Cost c; memset(&c, 0, sizeof c);
    const Tex* tx[3];
    for (int u = 0; u < 3; u++) tx[u] = tex_by_id(d->tex[u]);
    static uint32_t bound[3];
    if (memcmp(bound, d->tex, sizeof bound)) { memcpy(bound, d->tex, sizeof bound); cache_clear(); }
    c_sets = c_bytes / (c_line * c_line * 3) / c_ways; if (!c_sets) c_sets = 1;       /* (3 bytes a texel: the measured texture's) */
    c.draws = 1; c.nv = d->nv; c.ni = d->ni; c.instr = d->instr;
    static const unsigned size[4] = {4, 16, 32, 64};
    for (int k = 0; k < 4; k++) {                  /* FIFO of the last N shaded indices */
        uint16_t f[64]; unsigned h = 0, m = 0;
        for (unsigned i = 0; i < d->ni; i++) {
            unsigned j = 0;
            while (j < m && f[j] != idx[i]) j++;
            if (j < m) continue;
            c.run[k]++; f[h] = idx[i]; h = (h + 1) % size[k]; if (m < size[k]) m++;
        }
    }
    for (unsigned i = 0; i + 2 < d->ni; i += 3) {
        CV a[12], b[12]; CV *s = a, *t = b;
        for (int k = 0; k < 3; k++) {
            const WiiPicaVtx* q = &v[idx[i + k]];
            memcpy(a[k].p, q->pos, 16); for (int j = 0; j < 4; j++) a[k].c[j] = q->col[j]; memcpy(a[k].t, q->tc, sizeof a[k].t);
        }
        static const float pl[3][4] = {{0, 0, 0, 1}, {0, 0, -1, 0}, {0, 0, 1, 1}};
        int m = 3;
        c.tri++;
        for (int p = 0; p < 3 && m >= 3; p++) { m = clip_poly(s, m, t, pl[p]); CV* q = s; s = t; t = q; }
        int ok = 1;
        for (int k = 0; k < m; k++) if (s[k].p[3] < 1e-6f) ok = 0;
        if (ok) for (int k = 1; k + 1 < m; k++) { const CV tri[3] = {s[0], s[k], s[k + 1]}; raster(d, tx, tri, &c); }
    }
    if (g_draws) {
        printf("draw %4u nv %5llu ni %5llu instr/v %5.1f tri on %5llu frag %7llu atest- %6llu ztest- %6llu out %7llu blend %d z %d%d%d at %d ntex %d lod %.2f", n, c.nv, c.ni,
               c.nv ? (double)c.instr / c.nv : 0.0, c.tri_on, c.frag, c.frag_atest, c.frag_ztest, c.frag_out, d->st.blend_on, d->st.ztest_on, d->st.zfunc, d->st.zwrite,
               d->st.atest_on ? d->st.atest_func * 1000 + d->st.atest_ref : 0, d->st.ntex, c.frag ? c.lodsum / c.frag : 0.0);
        for (int u = 0; u < d->st.ntex; u++) if (tx[u]) printf(" [%ux%u f%u]", tx[u]->w, tx[u]->h, tx[u]->fmt);
        printf(" miss %llu", c.miss);
        for (int u = 0; u < d->st.ntex; u++) if (tx[u]) printf(" %s%d%d", d->st.tex[u].small ? "S" : "-", d->st.tex[u].wrap_s, d->st.tex[u].linear);
        printf(" stages %d\n", d->st.nstages);
    }
    unsigned long long *x = (unsigned long long*)&T, *y = (unsigned long long*)&c;
    for (unsigned i = 0; i < offsetof(Cost, lodsum) / 8; i++) x[i] += y[i];
    T.lodsum += c.lodsum;
}
static long area(int x, int y, int w, int h)       /* EFB rectangle -> pixels of the render target */
{
    const int x1 = x + w > 640 ? 640 : x + w, y1 = y + h > 528 ? 528 : y + h;
    return x1 <= x || y1 <= y ? 0 : lrintf((float)(x1 - x) * W / 640.0f) * lrintf((float)(y1 - y) * H / 528.0f);
}
int main(int argc, char** argv)
{
    if (argc < 2) { fprintf(stderr, "usage: gpu_cost FRAME.trc [--size WxH] [--draws] [--ppm OUT]\n"); return 1; }
    const char* ppm = NULL;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--draws")) g_draws = 1;
        if (i + 1 < argc && !strcmp(argv[i], "--size") && sscanf(argv[i + 1], "%dx%d", &W, &H) != 2) { fprintf(stderr, "--size WxH\n"); return 1; }
        if (i + 1 < argc && !strcmp(argv[i], "--cache") && sscanf(argv[i + 1], "%u,%u,%u", &c_bytes, &c_line, &c_ways) != 3) { fprintf(stderr, "--cache BYTES,LINE,WAYS\n"); return 1; }
        if (i + 1 < argc && !strcmp(argv[i], "--mips")) c_mips = atoi(argv[i + 1]);
        if (i + 1 < argc && !strcmp(argv[i], "--bias")) c_bias = atof(argv[i + 1]);
        if (i + 1 < argc && !strcmp(argv[i], "--ppm")) ppm = argv[i + 1];
    }
    FILE* f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END); const size_t n = (size_t)ftell(f); rewind(f);
    uint8_t* d = malloc(n + 1);
    if (!d || fread(d, 1, n, f) != n) { fprintf(stderr, "%s: read\n", argv[1]); return 1; }
    fclose(f);
    GpuTraceHead hd;
    if (n < sizeof hd || (memcpy(&hd, d, sizeof hd), memcmp(hd.magic, "GPUTRAC4", 8)) || hd.state_size != sizeof(WiiPicaState) || hd.vtx_size != sizeof(WiiPicaVtx) || hd.xf_size != sizeof(WiiGxXf) || hd.copy_size != sizeof(WiiGxCopy)) { fprintf(stderr, "%s: not a trace of this build\n", argv[1]); return 1; }
    g_z = malloc((size_t)W * H * 4); g_rgb = calloc((size_t)W * H, 3);
    for (int i = 0; i < W * H; i++) g_z[i] = 1.0f;
    size_t o = sizeof hd; unsigned nd = 0, bad = 0;
    while (o + 4 <= n) {
        uint32_t kind; memcpy(&kind, d + o, 4);
        if (kind == GPU_TRACE_TEX) {
            GpuTraceTex r; memcpy(&r, d + o, sizeof r); o += sizeof r;
            Tex* t = &g_tex[g_ntex++];
            if (g_ntex == 8192 || o + r.bytes > n) { bad = 1; break; }
            *t = (Tex){r.id, r.w, r.h, r.iw, r.ih, r.fmt, r.bytes, d + o, malloc((size_t)r.w * r.h * 4)};
            WiiGxTex g; memset(&g, 0, sizeof g); g.w = r.w; g.h = r.h; g.iw = r.w; g.ih = r.h; g.data = d + o; g.fmt = (uint8_t)r.fmt;
            for (unsigned y = 0; y < r.h; y++) for (unsigned x = 0; x < r.w; x++) wii_gx_texel(&g, x, y, t->a + 4 * ((size_t)y * r.w + x));   /* row = t coordinate */
            o += r.bytes;
        } else if (kind == GPU_TRACE_DRAW) {
            GpuTraceDraw r; memcpy(&r, d + o, sizeof r); o += sizeof r;
            const size_t vb = (size_t)r.nv * sizeof(WiiPicaVtx), ib = ((size_t)r.ni + (r.ni & 1)) * 2;
            if (o + vb + ib > n) { bad = 1; break; }
            draw(&r, (const WiiPicaVtx*)(const void*)(d + o), (const uint16_t*)(const void*)(d + o + vb), nd++);
            o += vb + ib;
        } else if (kind == GPU_TRACE_COPY) {
            GpuTraceCopy r; memcpy(&r, d + o, sizeof r); o += sizeof r;
            const long cl = (r.c.clear_rgb || r.c.clear_a || r.c.clear_z) ? area(r.c.x, r.c.y, r.c.w, r.c.h) : 0;
            unsigned rw, rh; long cp = 0;
            if (r.c.to_xfb) T.present += 320 * 228;
            else if (r.tw) { gx_copy_dims(r.tw, r.th, 1, &rw, &rh); cp = lrintf((float)rw * r.iw / r.tw) * lrintf((float)rh * r.ih / r.th); T.copies++; T.copy += (unsigned long long)cp; }
            T.clear += (unsigned long long)cl;
            if (g_draws) printf("copy %s %d,%d %dx%d -> %ux%u of %ux%u half %d: %ld fragments, clear rgb %d a %d z %d: %ld\n", r.c.to_xfb ? "XFB" : "tex", r.c.x, r.c.y, r.c.w, r.c.h, r.iw, r.ih, r.tw, r.th, r.c.half, cp, r.c.clear_rgb, r.c.clear_a, r.c.clear_z, cl);
            if (cl && r.c.clear_z) {
                const int x0 = r.c.x * W / 640, x1 = (r.c.x + r.c.w) * W / 640, y0 = r.c.y * H / 528, y1 = (r.c.y + r.c.h) * H / 528;
                for (int y = y0; y < y1 && y < H; y++) for (int x = x0; x < x1 && x < W; x++) g_z[(size_t)y * W + x] = (float)r.c.clear_zval / 16777215.0f;
            }
            if (ppm && r.c.to_xfb) {
                FILE* p = fopen(ppm, "wb");
                if (!p) { perror(ppm); return 1; }
                fprintf(p, "P6\n%d %d\n255\n", W, H); fwrite(g_rgb, 3, (size_t)W * H, p); fclose(p);
            }
        } else { bad = 1; break; }
    }
    if (bad) { fprintf(stderr, "%s: bad record at %zu\n", argv[1], o); return 1; }
    printf("%s at %dx%d: %llu draws, %llu copies | vertices %llu, indices %llu, shader instructions %.2f M (%.1f a vertex), runs with a cache of 4 / 16 / 32 / 64: %llu %llu %llu %llu\n", argv[1], W, H,
           T.draws, T.copies, T.nv, T.ni, T.instr / 1e6, T.nv ? (double)T.instr / T.nv : 0.0, T.run[0], T.run[1], T.run[2], T.run[3]);
    printf("  triangles %llu, on the target %llu (%llu of them clockwise)\n", T.tri, T.tri_on, T.tri_back);
    printf("  texture cache %u bytes, %u x %u texels, %u ways, smaller levels %d: %.0f K misses, %.0f K pixels with one\n", c_bytes, c_line, c_line, c_ways, c_mips, T.miss / 1e3, T.miss_px / 1e3);
    printf("  fragments %.0f K: %.0f K fail alpha, %.0f K fail depth, %.0f K written (%.0f K blended, %.0f K write depth, %.0f K without depth); textures 0 / 1 / 2 / 3: %.0f %.0f %.0f %.0f K; "
           "texels a pixel %.2f, %.0f K above 1.5\n", T.frag / 1e3, T.frag_atest / 1e3, T.frag_ztest / 1e3, T.frag_out / 1e3, T.frag_blend / 1e3, T.frag_zw / 1e3, T.frag_noz / 1e3, T.frag_tex[0] / 1e3,
           T.frag_tex[1] / 1e3, T.frag_tex[2] / 1e3, T.frag_tex[3] / 1e3, T.frag ? T.lodsum / T.frag : 0.0, T.texel_far / 1e3);
    printf("  clears %.0f K, EFB copies %.0f K, present %.0f K\n", T.clear / 1e3, T.copy / 1e3, T.present / 1e3);
    return 0;
}
