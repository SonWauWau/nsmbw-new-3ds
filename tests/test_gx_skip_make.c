/* test_gx_skip_make.c - random GX streams for test_gx_skip.sh (what wii_gx_opt_skip leaves out must not change a pixel).
 * Made of what the game does (hardware run 9): small light maps drawn beside the picture (rows 456 and below), copied to textures
 * and cleared, most of them the same as in the last frame; a mask in the EFB's alpha, copied whole (format 7) and drawn over the
 * picture; draws nobody can see; a scene that shows the copies.
 * usage: test_gx_skip_make SEED FRAMES OUT.dump OUT.ram [own]   own: no frame shows what an earlier one left (frames may be left out)
 * gcc -std=gnu11 -O2 test_gx_skip_make.c -o make */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint32_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static uint32_t below(uint32_t n) { return (rnd() >> 8) % n; }
static uint8_t *S, *D, *ram; static size_t sn, cap, dn;
#define RAMSZ 0x800000u
#define A_TEX 0x20000u          /* 8 textures 32x32 RGB565 / RGB5A3 */
#define A_DL 0x100000u
#define EFBT(i) (0x00F00000u + 0x10000u * (uint32_t)(i))
#define A8T 0x01200000u
static void w8(uint32_t v) { if (D) { D[dn++] = (uint8_t)v; return; } if (sn == cap) S = realloc(S, cap = cap ? 2 * cap : 1 << 16); S[sn++] = (uint8_t)v; }
static void w16(uint32_t v) { w8(v >> 8); w8(v); }
static void w32(uint32_t v) { w16(v >> 16); w16(v); }
static void wf(float f) { uint32_t u; memcpy(&u, &f, 4); w32(u); }
static void bp(unsigned r, uint32_t v) { w8(0x61); w32(r << 24 | (v & 0xFFFFFF)); }
static void cp(unsigned r, uint32_t v) { w8(8); w8(r); w32(v); }
static void xf(unsigned a, const float* f, unsigned n) { w8(0x10); w32((n - 1) << 16 | a); for (unsigned i = 0; i < n; i++) wf(f[i]); }
static void xf1(unsigned a, uint32_t v) { w8(0x10); w32(a); w32(v); }

typedef struct { int kind, tex[4], mask, strip; uint32_t col, blend, z, atest; float x0, y0, x1, y1, depth, ds, mx, my; int turned, lit, reg, cull, back; } Mat;     /* reg: the colour from the material register; cull: GX cull mode; back: wound the other way */
static int vx, vy, vw, vh;
static void view(int x, int y, int w, int h, int scissor)
{
    const float vp[6] = {(float)w / 2, -(float)h / 2, 16777215, 342 + (float)x + (float)w / 2, 342 + (float)y + (float)h / 2, 16777215};
    vx = x; vy = y; vw = w; vh = h;
    if (scissor < 2) xf(0x101A, vp, 6);          /* 2: the scissor alone */
    if (scissor) { bp(0x20, (342u + (uint32_t)x) << 12 | (342u + (uint32_t)y)); bp(0x21, (341u + (uint32_t)(x + w)) << 12 | (341u + (uint32_t)(y + h))); }
}
static void tex(unsigned unit, int t)            /* 0..7: from RAM; 8..: tile copy; 99: the A8 copy; 98: the same, its alpha read from the red one (the lit circle in the cave of 1-2) */
{
    if (t >= 98) { bp(0x80 + unit, 0); bp(0x88 + unit, 639 | 455 << 10 | 1u << 20); bp(0x94 + unit, A8T >> 5); return; }
    if (t >= 8) { bp(0x80 + unit, below(2) ? 1 << 4 : 0); bp(0x88 + unit, 31 | 31 << 10 | 6u << 20); bp(0x94 + unit, EFBT(t - 8) >> 5); return; }
    bp(0x80 + unit, 1 | 1 << 2); bp(0x88 + unit, 31 | 31 << 10 | (t & 1 ? 5u : 4u) << 20); bp(0x94 + unit, (A_TEX + 0x1000u * (uint32_t)t) >> 5);
}
static const uint32_t BLENDS[] = {0x18, 0x18, 0x18 | 1 | 5u << 5 | 4u << 8, 0x18 | 1 | 1u << 5 | 1u << 8, 0x18 | 1 | 1u << 5 | 4u << 8, 0x08 | 1 | 5u << 5 | 4u << 8,
                                  0x08 | 1 | 2u << 5, 0x10, 0x08, 0x18 | 1 | 1u << 8, 0x18 | 1 | 1u << 11, 0x08 | 1 | 1u << 5 | 2u << 8};
static void draw(const Mat* m)
{
    const int nt = m->kind == 0 ? 0 : m->kind == 3 ? 2 : m->kind == 4 ? 4 : 1;
    const float mv[12] = {1, 0, 0, m->mx, 0, 1, 0, m->my, 0, 0, 1, 0};
    xf(0, mv, 12);
    bp(0x00, 1u | 1u << 4 | (uint32_t)((nt ? nt : 1) - 1) << 10 | (uint32_t)m->cull << 14);
    bp(0x28, nt ? 1u << 6 | (uint32_t)(nt > 1) << 18 | (uint32_t)(nt > 1) << 12 : 0);
    if (nt > 2) bp(0x29, 2u | 1u << 6 | 3u << 12 | 1u << 18);
    for (int i = 0; i < nt; i++) tex((unsigned)i, m->tex[i]);
    bp(0xC0, m->kind == 0 ? 0x08FFFA : m->kind == 1 ? 0x08FFF8 : 0x08F8AF);
    bp(0xC1, (m->kind == 0 ? 0x08FFD0 : m->kind == 1 ? 0x08FFC0 : 0x08F2F0) | (m->tex[0] == 98 ? 1u << 2 : 0));      /* swap table 1: r, r, r, r */
    for (int i = 1; i < nt; i++) { bp(0xC0 + 2 * (unsigned)i, 0x08F08F); bp(0xC1 + 2 * (unsigned)i, i & 1 ? 0x08FF80 : 0x08E070 | 4u << 7); }
    bp(0x41, m->blend); bp(0x40, m->z); bp(0xF3, m->atest);
    const float tx = m->x1 - m->x0, k[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    static const int strip[4] = {0, 1, 3, 2};
    if (m->lit) xf1(0x100E, 7);                  /* lit by a black lamp, ambient white: the same colours, but always on the CPU path */
    if (m->reg) { xf1(0x100C, m->col); xf1(0x100E, m->lit ? 6 : 0); xf1(0x1010, 0); }
    w8(m->strip ? 0x98 : 0x80); w16(4); (void)tx;
    for (int i = 0; i < 4; i++) {
        const float* c = k[m->strip ? strip[m->back ? i ^ 1 : i] : m->back ? 3 - i : i];
        float x = m->x0 + c[0] * (m->x1 - m->x0), y = m->y0 + c[1] * (m->y1 - m->y0);
        if (m->turned) { x += (c[1] - 0.5f) * (m->y1 - m->y0) * 0.4f; y += (c[0] - 0.5f) * (m->x1 - m->x0) * 0.4f; }
        wf(2 * (x - (float)vx) / (float)vw - 1); wf(1 - 2 * (y - (float)vy) / (float)vh); wf(-m->depth);
        w32(m->reg ? 0x12345678u : m->col); wf(c[0] * m->ds); wf(c[1] * m->ds);
    }
    if (m->lit || m->reg) xf1(0x100E, 1);
    if (m->reg) xf1(0x1010, 1);
}
static int ntile;
static uint32_t colour(void) { static const uint8_t a[6] = {255, 255, 255, 0, 128, 7}; return (rnd() & 0xFFFFFF00u) | a[below(6)]; }
static uint32_t atest(void)       /* always, or a >= 128, a >= 1, a == 0, a < 128 */
{
    static const uint32_t t[4] = {0x80 | 6u << 16 | 7u << 19, 0x01 | 6u << 16 | 7u << 19, 0x00 | 2u << 16 | 7u << 19, 0x80 | 1u << 16 | 7u << 19};
    return below(3) ? 0x3F0000 : t[below(4)];
}
typedef struct { int cut, moved, n, clear, zc, x, y, w, fmt, twice, to, at, wipe; Mat m[4]; uint32_t cc; } Tile;
static int side_tex(int i, int own) { return i > 0 && below(3) == 0 ? 8 + (int)below((uint32_t)i) : !own && below(5) == 0 ? 8 + (int)below((uint32_t)ntile) : (int)below(8); }
static Mat side_mat(const Tile* q, int i, int first, int own)
{
    Mat m; memset(&m, 0, sizeof m);
    const float x = (float)q->x, y = (float)q->y;
    m.kind = (int)below(4); for (int k = 0; k < 4; k++) m.tex[k] = side_tex(i, own);
    m.col = colour(); m.blend = BLENDS[below(12)]; m.atest = atest(); m.z = below(5) < 3 ? 0 : below(4) ? 0x17 : 0x07;
    m.x0 = x; m.y0 = y; m.x1 = x + (float)q->w; m.y1 = y + 32; m.depth = below(20) ? -0.1f * (float)(3 + below(5)) : 0.5f; m.ds = below(3) ? 1 : 2;     /* now and then behind the eye: nothing to see */
    m.strip = (int)below(2);
    m.lit = !below(8);
    m.reg = !below(3);
    m.cull = below(3) ? 0 : 1 + (int)(below(8) ? below(2) : 2); m.back = (int)below(2);
    if (!below(q->w == 64 ? 2 : 4)) { m.x0 += (float)below((uint32_t)q->w - 8); m.y1 -= (float)below(16); m.turned = !below(3); }
    if (below(6) == 0) { m.x1 += 9; m.mx = 0.25f; }                                /* reaches out of the scissor */
    if (first) { m.x0 = x; m.y0 = y; m.x1 = x + (float)q->w; m.y1 = y + 32; m.mx = 0; m.turned = 0; m.blend = 0x18; m.atest = 0x3F0000; m.z = own ? 0x1F : 0; if (own) { m.depth = -0.7f; m.cull = (int)below(2); m.back = 0; } }     /* own: colour, alpha and depth are new */
    return m;
}
static void other(Mat* m, int i, int own, int first)        /* one thing of it changes */
{
    if (!(first && own) && !below(8)) { if (below(2)) m->back ^= 1; else m->cull = (int)below(3); return; }
    switch (first && own ? 1 + below(5) : below(7)) {              /* own: the first run stays where it is, it has to cover the tile */
    case 0: m->mx = m->mx == 0 ? 0.5f : 0; break;                                   /* the matrix alone */
    case 1: m->tex[0] = side_tex(i, own); break;
    case 2: m->kind = m->kind == 1 ? 2 : m->kind == 2 ? 1 : m->kind; break;         /* the TEV alone */
    case 6: m->depth = -0.1f * (float)(3 + below(5)); break;
    default: m->col = colour(); break;
    }
}
static void copy(int x, int y, int w, int h, uint32_t to, unsigned fmt, int half, int clear)
{
    bp(0x49, (uint32_t)x | (uint32_t)y << 10); bp(0x4A, (uint32_t)(w - 1) | (uint32_t)(h - 1) << 10); bp(0x4B, to >> 5);
    bp(0x52, fmt << 4 | (uint32_t)half << 9 | (uint32_t)clear << 11);
}
static void rec(FILE* f)
{
    uint8_t h[16] = {0, 0, 0, 1};
    while (sn & 31) w8(0);
    h[12] = (uint8_t)(sn >> 24); h[13] = (uint8_t)(sn >> 16); h[14] = (uint8_t)(sn >> 8); h[15] = (uint8_t)sn;
    fwrite(h, 1, 16, f); fwrite(S, 1, sn, f); sn = 0;
}
/* Six things too rare for chance, at places of their own: what they copy is shown at the bottom of the picture (shown) */
static void quad(int x, int y, float w, int kind, int t, uint32_t col, uint32_t blend, int lit)
{
    Mat m; memset(&m, 0, sizeof m);
    m.kind = kind; m.tex[0] = t; m.col = col; m.blend = blend; m.atest = 0x3F0000; m.lit = lit; m.ds = 1; m.depth = -0.5f;
    m.x0 = (float)x; m.y0 = (float)y; m.x1 = (float)x + w; m.y1 = (float)y + 32;
    view(x, y, 32, 32, 1); draw(&m);
    bp(0x41, 0x18); bp(0x40, 0x17); bp(0x4F, 0); bp(0x50, 0);
}
static void rare(void)
{
    static uint32_t c[4];
    for (int i = 0; i < 4; i++) if (!c[i] || below(3) == 0) c[i] = rnd() | 0xFF;
    const int A = 8 + ntile + 6, X = 24;
    /* a run waits, then the texture it reads is copied anew */
    quad(160, 488, 32, 0, 0, 0x4080C0FF, 0x18, 0); copy(160, 488, 32, 32, EFBT(A - 8), 6, 0, 1);
    quad(160, 456, 32, 1, A, ~0u, 0x18, 0);
    quad(160, 488, 32, 0, 0, c[0], 0x18, 0); copy(160, 488, 32, 32, EFBT(A - 8), 6, 0, 1);
    copy(160, 456, 32, 32, EFBT(A - 7), 6, 0, 1);
    /* what the last frame left there is drawn over by a run without a name; is cleared in part */
    quad(224, 456, 32, 0, 0, c[1], 0x18, 1); quad(224, 456, 12, 0, 0, 0xFF00FFFF, 0x18, 0); copy(224, 456, 32, 32, EFBT(A - 6), 6, 0, 0);
    quad(224, 456, 32, 0, 0, 0x20A040FF, 0x18, 0);
    bp(0x4F, 0xFF00 | (c[2] >> 8 & 0xFF)); bp(0x50, c[2] >> 16); copy(288, 456, 16, 16, EFBT(X), 6, 0, 1);
    quad(288, 456, 12, 0, 0, 0xFF00FFFF, 0x18, 0); copy(288, 456, 32, 32, EFBT(A - 5), 6, 0, 0);
    quad(288, 456, 32, 0, 0, 0x20A040FF, 0x18, 0);
    /* the same see-through run every time over a ground of another colour */
    bp(0x4F, 0xFF00 | (c[3] >> 8 & 0xFF)); bp(0x50, c[3] >> 16); copy(352, 456, 32, 32, EFBT(X), 6, 0, 1);
    quad(352, 456, 32, 0, 0, 0xFF408080, 0x18 | 1 | 5u << 5 | 4u << 8, 0); copy(352, 456, 32, 32, EFBT(A - 4), 6, 0, 0);
    /* the same run with a depth test: in front of the ground or behind it */
    bp(0x4F, 0xFF20); bp(0x50, 0x6040); bp(0x51, c[3] & 0x100 ? 0xFFFFFF : 0x200000); copy(416, 456, 32, 32, EFBT(X), 6, 0, 1); bp(0x51, 0xFFFFFF);
    Mat m; memset(&m, 0, sizeof m);
    m.col = 0xFFE000FF; m.blend = 0x18; m.atest = 0x3F0000; m.ds = 1; m.depth = -0.5f; m.z = 0x07; m.x0 = 416; m.y0 = 456; m.x1 = 448; m.y1 = 488;
    view(416, 456, 32, 32, 1); draw(&m);
    bp(0x41, 0x18); bp(0x40, 0x17); bp(0x4F, 0); bp(0x50, 0); copy(416, 456, 32, 32, EFBT(A - 3), 6, 0, 0);
    /* the same run painted over the ground or added to it */
    bp(0x4F, 0xFF20); bp(0x50, 0x6040); copy(480, 456, 32, 32, EFBT(X), 6, 0, 1);
    quad(480, 456, 32, 0, 0, 0x406080FF, c[3] & 0x200 ? 0x18 : 0x18 | 1 | 1u << 5 | 1u << 8, 0); copy(480, 456, 32, 32, EFBT(A - 2), 6, 0, 0);
}
/* frames that stand alone: a run that is the same every time, its clear (saved, the last frame left that colour there), then a small one of
 * another colour on that ground: the EFB must really hold it (wii_gx_efb_anew) */
static void stands(int end)                /* (at the end of the frame its clear once more: wii_gx.c knows two colours of the EFB, the last ones) */
{
    const int A = 8 + ntile + 6;
    for (int k = end ? 2 : 0; k < (end ? 3 : 2); k++) {
        if (k == 1) quad(288, 456, 12, 0, 0, rnd() | 0xFF, 0x18, 0); else if (!k) quad(288, 456, 32, 0, 0, 0x20A040FF, 0x18, 0);
        bp(0x41, 0x18); bp(0x40, 0x17); bp(0x4F, 0xFFC0); bp(0x50, 0x3080); copy(288, 456, 32, 32, EFBT(k == 2 ? 24 : A - 8 + k), 6, 0, 1);
    }
    bp(0x4F, 0); bp(0x50, 0);
}
static void shown(void)
{
    for (int i = 0; i < 6; i++) {
        Mat m; memset(&m, 0, sizeof m);
        m.kind = 1; m.tex[0] = 8 + ntile + 7 + i; m.col = ~0u; m.blend = 0x18; m.atest = 0x3F0000; m.ds = 1; m.depth = -0.01f;
        m.x0 = 20 + 50 * (float)i; m.x1 = m.x0 + 40; m.y0 = 410; m.y1 = 450; draw(&m);
    }
}
int main(int argc, char** argv)
{
    if (argc < 5) return 2;
    const int frames = atoi(argv[2]), own = argc > 5;
    rs = (uint32_t)atoi(argv[1]) * 7919u + 1; ram = calloc(1, RAMSZ);
    FILE* f = fopen(argv[3], "wb"); if (!f) return 1;
    fwrite("WIIGXDMP\0\0\0\0", 1, 12, f);
    for (uint32_t i = 0; i < 0x8000; i++) ram[A_TEX + i] = (uint8_t)rnd();
    for (uint32_t i = 0; i < 0x1000; i++) ram[A_TEX + 0x3000 + i] = 0;               /* one all transparent */
    ntile = 3 + (int)below(6);
    Tile t[9]; memset(t, 0, sizeof t);
    cp(0x50, 1u << 9 | 1u << 13); cp(0x60, 1); cp(0x70, 1u | 4u << 1 | 1u << 13 | 5u << 14 | 1u << 21 | 4u << 22); cp(0x80, 0x80000000u); cp(0x90, 0);
    const float id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, pr[6] = {1, 0, 1, 0, -1, 0};
    xf(0x1020, pr, 6); xf1(0x1026, 1); xf1(0x1009, 1); xf1(0x100A, ~0u); xf1(0x100E, 1); xf1(0x1010, 1); xf1(0x103F, 1); xf1(0x1040, 0x5u << 7); xf1(0x1018, 0x3Cu << 6); xf1(0x1050, 0x3D);
    xf(0xF0, id, 12);
    bp(0xF6, 0x4); bp(0xF7, 0xE); bp(0xF8, 0); bp(0xF9, 0); bp(0x59, 342 >> 1 << 10 | 342 >> 1); bp(0x43, 1); bp(0x51, 0xFFFFFF);
    uint32_t dl = A_DL, bg = rnd();
    Mat scene[24], mask[3]; int nscene = 0, nmask = 0;
    int late[2] = {0, 1};
    for (int fr = 0; fr < frames; fr++) {
        for (int k = 0; k < 2; k++) if (below(8) == 0) late[k] = (int)below((uint32_t)ntile + 2);
        const uint32_t pe = below(12) ? 1 : 0;
        bp(0x43, own ? 1 : pe); if (own) stands(0);                                                /* now and then an EFB without alpha */
        int anew = 0;
        for (int i = 0; i < ntile; i++) {
            Tile* q = &t[i];
            if (!q->n || below(12) == 0 || (own && anew)) {                          /* another light map; else that of the last frame */
                anew = 1;                                                            /* (own: those after it may stand on what it left) */
                q->w = below(3) ? 32 : 64; q->x = 32 * (int)below(q->w == 64 ? 2 : 3); q->y = below(3) ? 456 : 488;
                if (i && !own && below(2)) { q->w = t[i - 1].w; q->x = t[i - 1].x; q->y = t[i - 1].y; }     /* where the last one was */
                q->n = 1 + (int)below(3); q->clear = below(8) ? (int)below(3) : 3; q->zc = (int)below(2); q->twice = !below(4); q->cc = below(3) ? 0 : rnd();
                q->fmt = below(4) ? 6 : below(2) ? 5 : 7; q->to = !own && i > 1 && below(4) == 0 ? (int)below((uint32_t)i) : i; q->at = q->w == 64 ? 32 * (int)below(2) : 0;
                int ground = !own && below(3);                                       /* the first run may show what is there */
                for (int k = 0; own && k < i; k++) if (t[k].x == q->x && t[k].y == q->y && t[k].w == q->w && q->w == 32) ground = t[k].clear == 1 && t[k].zc ? 1 : ground;
                                                   else if (t[k].x < q->x + q->w && t[k].x + t[k].w > q->x && t[k].y == q->y) ground = 0;
                for (int k = 0; k < q->n; k++) q->m[k] = side_mat(q, i, k == 0 && !ground, own);
            } else if (below(3) == 0) { const int k = (int)below((uint32_t)q->n); other(&q->m[k], i, own, k == 0); }
            else if (below(9) == 0) q->fmt = q->fmt == 7 ? 6 : 7;
            else if (below(9) == 0) q->cc = rnd();
            else if (!own && below(9) == 0) q->cut = q->cut ? 0 : 8;                 /* the scissor alone, the view alone */
            else if (!own && below(9) == 0) q->moved = !q->moved;
            view(q->x + 4 * q->moved, q->y, q->w, 32, 0); view(q->x, q->y, q->w, 32, 1 + q->moved);
            if (q->cut) bp(0x20, (342u + (uint32_t)(q->x + q->cut)) << 12 | (342u + (uint32_t)q->y));
            if (!own && i && below(8) == 0) { bp(0x41, 0x18); bp(0x40, 0x17); bp(0x4F, rnd() & 0xFFFF); copy(q->x, q->y, 16, 16, EFBT(ntile + 2), 6, 0, 1); }     /* a part is cleared */
            for (int k = 0; k < q->n; k++) {
                const int list = below(3) == 0 && dl < RAMSZ - 0x1000;               /* some through a display list */
                if (list) { D = ram + dl; dn = 0; }
                draw(&q->m[k]);
                if (list) { while (dn & 31) w8(0); D = NULL; w8(0x40); w32(dl); w32((uint32_t)dn); dl += (uint32_t)dn; }
            }
            bp(0x41, q->clear == 2 ? 0x08 : q->clear == 3 ? 0x10 : 0x18); bp(0x40, q->zc ? 0x17 : 0x07);
            bp(0x4F, q->cc & 0xFFFF); bp(0x50, q->cc >> 16);
            if (q->twice) copy(q->x + (q->w == 64 && q->n > 1 ? 32 - q->at : q->at), q->y, 32, 32, EFBT(q->to), (unsigned)q->fmt, 0, 0);     /* (wide: the other half) */
            copy(q->x + q->at, q->y, 32, 32, EFBT(q->twice ? ntile + i % 2 : q->to), (unsigned)q->fmt, 0, q->clear > 0);
        }
        if (!own) for (int k = 0; k < 2; k++) {                                      /* what a tile left there, later: what it read may have changed by now */
            const Tile* q = &t[late[k]];
            if (late[k] < ntile && !q->clear && below(2)) { Mat m = q->m[0]; view(q->x, q->y, q->w, 32, 1); m.col = colour(); m.blend = BLENDS[below(12)]; m.y1 -= 14; draw(&m); }
            if (late[k] < ntile && !q->clear) { bp(0x41, 0x18); bp(0x40, 0x17); copy(q->x, q->y, 32, 32, EFBT(ntile + 4 + k), 6, 0, 0); }
        }
        if (!own) rare();
        view(0, 0, 640, 456, 1); bp(0x43, pe);
        if (!nscene || below(6) == 0) {
            nscene = 4 + (int)below(16);
            for (int k = 0; k < nscene; k++) {
                Mat* m = &scene[k]; memset(m, 0, sizeof *m);
                m->kind = below(9) ? (int)below(4) : 4;
                for (int i = 0; i < 4; i++) m->tex[i] = below(8) == 0 && !own ? 8 + ntile + 4 + (int)below(2) : below(3) ? 8 + (int)below((uint32_t)ntile) : (int)below(8);
                m->col = colour(); m->blend = BLENDS[below(12)]; m->atest = atest(); m->z = below(3) ? 0x17 : below(2) ? 0x07 : 0;
                m->x0 = (float)below(600) - 20; m->y0 = (float)below(420) - 20; m->x1 = m->x0 + 8 + (float)below(300); m->y1 = m->y0 + 8 + (float)below(200);
                m->depth = -0.05f - 0.9f * (float)below(1000) / 1000; m->ds = 1 + (float)below(3); m->turned = !below(3); m->strip = (int)below(2); m->cull = below(2) ? 0 : 1 + (int)below(2); m->back = (int)below(2);
            }
            nmask = (int)below(3);
            for (int k = 0; k < nmask; k++) {                                        /* a mask: alpha alone, small */
                Mat* m = &mask[k]; memset(m, 0, sizeof *m);
                m->kind = (int)below(3); m->tex[0] = (int)below(8); m->col = colour(); m->blend = 0x10; m->atest = 0x3F0000; m->z = 0x07;
                m->x0 = (float)below(560); m->y0 = (float)below(400); m->x1 = m->x0 + 6 + (float)below(80); m->y1 = m->y0 + 6 + (float)below(50); m->depth = -0.3f; m->ds = 1; m->turned = (int)below(2);
            }
        }
        for (int k = 0; k < nmask; k++) if (below(3) == 0) { mask[k].x0 += 3; mask[k].x1 += 3; }
        const int alpha = below(5) != 0;                                             /* its colour writes leave the alpha alone, then the masks */
        for (int k = 0; k < nscene; k++) { Mat m = scene[k]; if (m.kind == 0 && below(4) == 0) m.col = colour(); if (alpha) m.blend &= ~0x10u; draw(&m); }
        if (alpha) {
            for (int k = 0; k < nmask; k++) draw(&mask[k]);
            bp(0x41, 0x10); bp(0x40, 0x07); bp(0x4F, below(4) ? 0 : 0x8000); bp(0x50, 0);
            copy(0, 0, 640, 456, A8T, 7, 0, 1);
            Mat m; memset(&m, 0, sizeof m);
            m.kind = 1 + (int)below(2); m.tex[0] = 98 + (int)below(2); m.col = colour(); m.blend = below(3) ? 0x08 | 1 | 5u << 5 | 4u << 8 : 0x08 | 1 | 1u << 5 | 1u << 8; m.atest = 0x3F0000; m.x1 = 640; m.y1 = 456; m.depth = -0.2f; m.ds = 1;
            draw(&m);
            if (below(3) == 0) { m.x0 = 40; m.x1 = 360; m.y0 = 20; m.y1 = 248; draw(&m); }     /* once more, small, in the same state */
        }
        if (nscene && below(3) == 0) {                                               /* a copy of another colour between two draws in one state */
            Mat m; memset(&m, 0, sizeof m);
            const int to = (int)below((uint32_t)ntile);
            m.kind = 1; m.tex[0] = 8 + to; m.col = ~0u; m.blend = 0x18; m.atest = 0x3F0000; m.z = 0x17; m.x0 = 500; m.y0 = 300; m.x1 = 540; m.y1 = 340; m.depth = -0.01f; m.ds = 1;
            const int again = (int)below(2);                                         /* the very same copy twice: first of a picture, then of the clear colour */
            if (again) quad(64, 488, own ? 32 : 20, 1, (int)below(8), colour(), 0x18, 0);
            view(0, 0, 640, 456, 1); bp(0x41, 0x18); bp(0x40, 0x17); bp(0x4F, rnd() & 0xFFFF); bp(0x50, rnd() & 0xFFFF);
            copy(64, 488, 32, 32, EFBT(again ? to : ntile + 3), 6, 0, 1); draw(&m); copy(64, 488, 32, 32, EFBT(to), 6, 0, 1); m.x0 += 50; m.x1 += 50; draw(&m);
        }
        if (!own) shown();
        else { Mat m; memset(&m, 0, sizeof m); m.kind = 1; m.tex[0] = 8 + ntile + 7; m.col = ~0u; m.blend = 0x18; m.atest = 0x3F0000; m.ds = 1; m.depth = -0.01f; m.x0 = 20; m.x1 = 60; m.y0 = 410; m.y1 = 450; draw(&m); stands(1); }
        if (below(8) == 0) bg = rnd();
        bp(0x41, 0x18); bp(0x40, 0x17); bp(0x4F, (bg & 0xFF) | (bg >> 9 & 1 ? 0 : bg >> 10 & 1 ? 0xFF00 : 0x5A00)); bp(0x50, bg >> 16);
        bp(0x49, 0); bp(0x4A, 639 | 455 << 10); bp(0x52, 1u << 14 | 1u << 11);
        rec(f);
    }
    fclose(f);
    if (!(f = fopen(argv[4], "wb"))) return 1;
    fwrite(ram, 1, RAMSZ, f); fclose(f);
    return 0;
}
