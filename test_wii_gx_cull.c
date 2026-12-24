/* test_wii_gx_cull.c - the GX cull mode (BP 0x00 bits 14-15) and the winding of what the backend gets (2026-12-23; before, both sides of
 * every triangle were drawn, and every second triangle of a strip was handed on the wrong way round).
 * One rectangle as quads, triangles, a strip and a fan, wound both ways, in every cull mode, through the CPU path and through the GPU
 * transform: the triangles must cover it exactly once, all wound like the first, and WiiPicaState cull must drop them exactly when the
 * GX does: a front face is wound clockwise on the screen; 1 drops the backs, 2 the fronts, 3 all. 
 * (That "clockwise" is right was seen on the recorded scenes: the other way round the world map loses 280 000 of 290 000 pixels.)
 * gcc -std=c11 -I. wii_gx.c test_wii_gx_cull.c -lm */
#include <math.h>
#define main cache_main
#include "test_wii_gx_cache.c"
#undef main
static double area; static int cw, ccw, cull, runs;      /* of the last runs: doubled area drawn, triangles by winding (y down) */
static void add(const WiiPicaState* s, double x[3], double y[3])
{
    const double a = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
    cw += a > 0; ccw += a < 0;
    if (s->cull == WII_PICA_CULL_NONE || (s->cull == WII_PICA_CULL_CW && a < 0) || (s->cull == WII_PICA_CULL_CCW && a > 0)) area += fabs(a);
}
static void c_draw(void* u, const WiiPicaState* s, const WiiPicaVtx* v, unsigned nv, const uint16_t* i, unsigned ni)
{
    (void)u; (void)nv; runs++; cull = s->cull;
    for (unsigned k = 0; k + 2 < ni; k += 3) { double x[3], y[3]; for (int c = 0; c < 3; c++) { const float* p = v[i[k + (unsigned)c]].pos; x[c] = p[0] / p[3]; y[c] = -p[1] / p[3]; } add(s, x, y); }
}
static void c_xf(void* u, const WiiPicaState* s, const WiiGxXf* x, const uint8_t* d, unsigned nv, const uint16_t* i, unsigned ni)
{
    (void)u; (void)nv; runs++; cull = s->cull;
    for (unsigned k = 0; k + 2 < ni; k += 3) {
        double X[3], Y[3];
        for (int c = 0; c < 3; c++) {
            float p[3]; double e[4], q[4] = {0, 0, 0, 1};
            wii_xf_chunk_pos(&x->in[WII_GX_XF_POS], d, i[k + (unsigned)c], p);
            for (int r = 0; r < 3; r++) q[r] = x->xfm[4 * r] * p[0] + x->xfm[4 * r + 1] * p[1] + x->xfm[4 * r + 2] * p[2] + x->xfm[4 * r + 3];
            for (int r = 0; r < 4; r++) e[r] = x->view_clip[r][0] * q[0] + x->view_clip[r][1] * q[1] + x->view_clip[r][2] * q[2] + x->view_clip[r][3];
            X[c] = e[0] / e[3]; Y[c] = -e[1] / e[3];
        }
        add(s, X, Y);
    }
}
static unsigned order[64]; static int n_v;
static float at[64][2];
static void shape(unsigned prim, int back, float x0, float y0, float x1, float y1)    /* clockwise with y up in view space = on the screen */
{
    n_v = 0;
    #define V(x, y) (at[n_v][0] = (x), at[n_v][1] = (y), n_v++)
    if (prim == 0x80) for (int k = 0; k < 2; k++) { const float a = k ? (x0 + x1) / 2 : x0, b = k ? x1 : (x0 + x1) / 2; V(a, y1); V(b, y1); V(b, y0); V(a, y0); }
    else if (prim == 0x90) { V(x0, y1); V(x1, y1); V(x1, y0); V(x0, y1); V(x1, y0); V(x0, y0); }
    else if (prim == 0x98) for (int k = 0; k < 6; k++) { const float a = x0 + (x1 - x0) * (float)k / 5; V(a, y0); V(a, y1); }    /* bottom, top, bottom ..: its first triangle is clockwise */
    else { V(x0, y1); V((x0 + x1) / 2, y1); V(x1, y1); V(x1, y0); V(x0, y0); }
    for (int k = 0; k < n_v; k++) order[k] = (unsigned)k;
    if (back) {                                  /* the mirror image has the other winding */
        for (int k = 0; k < n_v; k++) at[k][0] = x0 + x1 - at[k][0];
    }
}
static void emit(unsigned prim)
{
    w8(prim); w8(0); w8((uint32_t)n_v);
    for (int k = 0; k < n_v; k++) { w32(fu(at[order[k]][0])); w32(fu(at[order[k]][1])); w32(fu(-100)); w32(0); w32(0); }
}
static void frame_end(void) { bp(0x49, 0); bp(0x4A, 639 | 527 << 10); bp(0x52, 1 << 14 | 1 << 11); send(); }
int main(void)
{
    static WiiGxBackend be;
    be.draw = c_draw; be.copy = be_copy; be.tex_alloc = be_talloc; be.tex_free = be_tfree;
    static const unsigned prims[4] = {0x80, 0x90, 0x98, 0xA0};
    double one[2] = {0, 0};
    for (int gpu = 0; gpu < 2; gpu++) {
        be.xf_alloc = gpu ? be_alloc : NULL; be.xf_draw = gpu ? c_xf : NULL;
        other_be = &be; setup(1, 3 << 20);
        cp(0x50, 1 << 9); cp(0x60, 1);           /* position and texcoord in the list itself */
        frame_end();                             /* the picture rectangle is known from here on */
        for (int p = 0; p < 4; p++)
            for (int back = 0; back < 2; back++)
                for (unsigned mode = 0; mode < 4; mode++) {
                    shape(prims[p], back, -40, -30, 35, 25);
                    bp(0x00, 1 | 1 << 4 | mode << 14);
                    area = 0; cw = ccw = runs = 0; cull = -1;
                    emit(prims[p]); frame_end();
                    const int gone = mode == 3 || mode == (back ? 1u : 2u);
                    if (!p && !back && !mode) one[gpu] = area;
                    CHECK(gone ? area == 0 : fabs(area - one[gpu]) < 1e-3 * one[gpu] && area > 0.1, "primitive %02X, %s, cull mode %u, %s path: area %g of %g", prims[p], back ? "back" : "front", mode, gpu ? "GPU" : "CPU", area, one[gpu]);
                    if (mode != 3) CHECK(runs == 1 && (back ? ccw && !cw : cw && !ccw), "primitive %02X, %s: %d triangles clockwise, %d the other way", prims[p], back ? "back" : "front", cw, ccw);
                    else CHECK(runs == 0, "all culled, yet %d runs were handed on", runs);
                }
        wii_gx_shutdown();
    }
    CHECK(fabs(one[0] - one[1]) < 1e-3 * one[0], "the two paths: area %g and %g", one[0], one[1]);
    printf("cull mode and winding: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
