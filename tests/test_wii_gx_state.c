/* test_wii_gx_state.c - wii_gx.c makes its GPU state, TEV map and vertex plan again only when a register they read really
 * changed. Random streams: one to three registers get a flipped bit, a new or the same value, an old value back; then a draw.
 * wii_gx_opt_state_check makes everything from scratch before every draw and compares: a register whose change goes unnoticed
 * is found here even if the game never changes it alone.
 * gcc -std=c11 -I. wii_gx.c test_wii_gx_state.c -lm */
#include <math.h>
#define main cache_main
#include "test_wii_gx_cache.c"
#undef main
static unsigned n_cpu, n_gpu;
static void any_draw(void* u, const WiiPicaState* s, const WiiPicaVtx* v, unsigned nv, const uint16_t* i, unsigned ni) { (void)u; (void)s; (void)v; (void)nv; (void)i; (void)ni; n_cpu++; }
/* the backend's copy of the matrix rows, kept up to date only through rows_dirty as gx_citro.c / gx_direct.c do */
static float mirror[WII_GX_XF_ROWS][4]; static unsigned rows_old, rows_sent, not_finite;
static void any_xf(void* u, const WiiPicaState* s, const WiiGxXf* x, const uint8_t* d, unsigned nv, const uint16_t* i, unsigned ni)
{
    (void)u; (void)s; (void)d; (void)nv; (void)i; (void)ni; n_gpu++;
    for (unsigned r = 0; r < WII_GX_XF_ROWS; r++) if (x->rows_dirty[r >> 5] >> (r & 31) & 1) { memcpy(mirror[r], x->xfm + 4 * r, 16); rows_sent++; }
    rows_old += memcmp(mirror, x->xfm, sizeof mirror) != 0;
    for (unsigned k = 0; k < WII_GX_XF_ROWS * 4; k++) not_finite += !isfinite(x->xfm[k]);     /* NaN can stop the PICA */
    for (unsigned k = 0; k < 16; k++) not_finite += !isfinite(x->view_clip[k / 4][k % 4]);
    for (unsigned k = 0; k < 36; k++) not_finite += !isfinite(((const float*)x->up)[k]);
}

typedef struct { int kind; uint32_t reg, val, old, mask; } R;     /* kind 0 BP, 1 CP, 2 XF, 3 BP color K (bit 23) */
static R r_[256]; static int nr;
static void reg(int kind, uint32_t a, uint32_t val, uint32_t mask) { r_[nr++] = (R){kind, a, val, val, mask}; }
static void put(const R* r)
{
    if (r->kind == 1) cp(r->reg, r->val);
    else if (r->kind == 2) xf1(r->reg, r->val);
    else bp(r->reg, r->kind == 3 ? r->val | 0x800000 : r->val);
}
int main(void)
{
    static const uint32_t bad_f[4] = {0x7FC00000u, 0xFFC00001u, 0x7F800000u, 0xFF800000u};
    static WiiGxBackend be;
    be.draw = any_draw; be.copy = be_copy; be.tex_alloc = be_talloc; be.tex_free = be_tfree; be.xf_alloc = be_alloc; be.xf_draw = any_xf; be.vc_pool = be_pool;
    other_be = &be; wii_gx_opt_state_check = 1;
    setup(1, 3 << 20);
    /* the registers as setup() left them, and the bits that may change */
    reg(0, 0x00, 1 | 1 << 4, 0x07FC3F);
    for (unsigned i = 0; i < 9; i++) reg(0, 0x06 + i, 0, 0xFFFFFF);
    for (unsigned i = 0; i < 16; i++) reg(0, 0x10 + i, 0, 0x1FFFFF);
    reg(0, 0x20, 342 << 12 | 342, 0x3F03F); reg(0, 0x21, (342 + 639) << 12 | (342 + 527), 0x3F03F);
    for (unsigned i = 0x25; i <= 0x27; i++) reg(0, i, 0, 0xFFFFFF);
    for (unsigned i = 0; i < 8; i++) reg(0, 0x28 + i, i ? 0 : 1 << 6, 0x3FF3FF);
    reg(0, 0x40, 0, 0x1F); reg(0, 0x41, 3 << 3, 0xFFFF); reg(0, 0x43, 0, 0x47);
    for (unsigned i = 0; i < 4; i++) {
        for (unsigned b = 0; b < 2; b++) {
            const unsigned o = b ? 0x20 : 0;
            reg(0, 0x80 + o + i, 0, 0x1F); reg(0, 0x88 + o + i, 31 | 31 << 10 | 4 << 20, 0xF00000 | 24 << 10 | 24);
            reg(0, 0x94 + o + i, (A_TEX + 0x1000u * i) >> 5, 0x380); reg(0, 0x98 + o + i, 0, 0xC01);
        }
    }
    for (unsigned i = 0; i < 32; i++) reg(0, 0xC0 + i, i ? 7 << 4 | 7 << 7 | 7 << 10 | 4 << 13 | 1 << 19 : 15 | 15 << 4 | 15 << 8 | 8 << 12 | 1 << 19, 0xFFFFFF);
    for (unsigned i = 0; i < 8; i++) { reg(0, 0xE0 + i, 0, 0x7FF7FF); reg(3, 0xE0 + i, 0, 0x0FF0FF); }
    reg(0, 0xF3, 7 << 16 | 7 << 19, 0xFFFFFF);
    for (unsigned i = 0; i < 8; i++) reg(0, 0xF6 + i, i == 0 ? 1 << 2 : i == 1 ? 2 | 3 << 2 : 0, 0xFFFFFF);
    reg(1, 0x30, 30 << 6, 0xFFF); reg(1, 0x40, 0, 0xFFF);
    reg(1, 0x50, 2 << 9, 0x1E1FF & ~(3u << 9)); reg(1, 0x60, 2, 0xF); reg(1, 0x70, 1 | 4 << 1 | 1 << 21 | 4 << 22, 0x3FE3FDFF); reg(1, 0x80, 0, 0x7FFFFFFF); reg(1, 0x90, 0, 0xFFFFFFFF);
    reg(1, 0x51, 0, 0); reg(1, 0x71, 1 | 4 << 1 | 1 << 21 | 4 << 22, 0x3FE3FDFF);
    for (unsigned i = 0; i < 12; i++) { reg(1, 0xA0 + i, i < 4 ? A_POS : A_TC, 0x7000); reg(1, 0xB0 + i, i ? 8 : 12, 0x1F); }
    for (unsigned i = 0; i < 6; i++) { reg(2, 0x101A + i, fu(320), 0x7F0000); reg(2, 0x1020 + i, fu(0.01f), 0x7F0000); }
    reg(2, 0x1026, 1, 1); reg(2, 0x1009, 1, 3); reg(2, 0x1012, 0, 1); reg(2, 0x103F, 1, 7); reg(2, 0x1018, 30 << 6, 0xFFF); reg(2, 0x1019, 0, 0xFFF);
    for (unsigned i = 0; i < 2; i++) { reg(2, 0x100A + i, 0x40404040, ~0u); reg(2, 0x100C + i, ~0u, ~0u); reg(2, 0x100E + i, 0, 0x7843); reg(2, 0x1010 + i, 0, 0x7843); }
    for (unsigned i = 0; i < 8; i++) { reg(2, 0x1040 + i, 5 << 7, 0xFB6); reg(2, 0x1050 + i, 0, 0x13F); }
    for (unsigned i = 0; i < 20; i++) reg(2, i * 7 % 0x100, 0, 0x3F0000);
    CHECK(nr <= 256, "%d registers", nr);
    for (int i = 0; i < nr; i++) put(&r_[i]);
    uint8_t* dl = ram + A_DL + 0x8000;            /* three vertices of zeros, whatever their size; the rest is padding */
    memset(dl, 0, 2048); wii_gx_touch(0x80000000u + A_DL + 0x8000, 2048);
    enum { STEPS = 60000 }; int scale_only = 0;
    for (int s = 0; s < STEPS; s++) {
        for (int k = scale_only ? 0 : 1 + (int)(rnd() % 3); k; k--) {
            R* r = &r_[rnd() % (unsigned)nr];
            const uint32_t v = r->val;
            switch (rnd() % 6) {
            case 0: case 1: r->val ^= (1u << (rnd() & 31)) & r->mask; break;
            case 2: r->val = (r->val & ~r->mask) | (rnd() & r->mask); break;
            case 3: r->val = r->old; break;
            case 4: break;                       /* the same value again */
            default: if (r->kind == 0) { const uint32_t m = rnd() & 0xFFFFFF; r->val = (r->val & ~m) | ((r->val ^ (rnd() & r->mask)) & m); bp(0xFE, m); } break;   /* masked write */
            }
            if (rnd() % 4 == 0) r->old = v;
            put(r);
        }
        if (rnd() % 512 == 0) for (int i = 0; i < nr; i++) { r_[i].val = r_[i].old; put(&r_[i]); }
        if (rnd() % 64 == 0) { const int t = (int)(rnd() % TEXS); fill_tex(t, 1); }
        if (rnd() % 100 == 0) { bp(0x49, rnd() & 0xF); bp(0x4A, 639 | (400 + (rnd() & 31)) << 10); bp(0x52, 1 << 14 | 1 << 11); }                             /* to the screen */
        else if (rnd() % 200 == 0) { bp(0x49, 0); bp(0x4A, (rnd() & 1 ? 31 : 63) | 31 << 10); bp(0x4B, (A_TEX + 0x1000u * (rnd() & 7)) >> 5); bp(0x52, rnd() & 1 << 9); }   /* to a texture */
        if (rnd() % 300 == 0) { bp(0x64, A_TEX >> 5); bp(0x65, 1 << 10 | (rnd() & 1)); }                                                                    /* a palette */
        if (rnd() % 8 == 0) {                        /* a matrix load, some of it as before, now and then past the end of the matrices */
            const unsigned n = 1 + rnd() % 16, at = rnd() % (WII_GX_XF_ROWS * 4 + 8);
            w8(0x10); w32((n - 1) << 16 | at);
            for (unsigned k = 0; k < n; k++) w32(rnd() % 4 ? 0 : rnd() % 16 ? fu((float)(rnd() % 4)) : bad_f[rnd() % 4]);
        }
        if (rnd() % 64 == 0) xf1(rnd() % 2 ? 0x1020 + rnd() % 6 : rnd() % 2 ? 0x101A + rnd() % 6 : 0x500 + rnd() % 0x100, bad_f[rnd() % 4]);
        if (rnd() % 8 == 0)                          /* only another texcoord for the first texture, there and back: plans found again */
            for (int i = 0; i < nr; i++) {
                R* r = &r_[i];
                if (r->kind == 2 && r->reg == 0x103F && (r->val & 7) < 2) { r->val = 2; put(r); }
                if (r->kind == 0 && r->reg == 0x28) { r->val = (r->val & ~0x30u) ^ 8u; put(r); }
            }
        if (rnd() % 32 == 0) {                       /* an indirect stage that is baked, and only its scale changes, there and back */
            for (int i = 0; i < nr; i++) {
                R* r = &r_[i];
                if (r->kind == 2 && r->reg == 0x103F) { r->val = 2; put(r); }
                if (r->kind == 0 && r->reg == 0x00) { r->val = (r->val & 0x3FF) | 1u << 16; put(r); }       /* one stage, one indirect one */
                if (r->kind == 0 && r->reg == 0x28) { r->val = 1u << 6; put(r); }
                if (r->kind == 0 && r->reg == 0x10) { r->val = 6u << 13 | 6u << 16 | 1u << 9; put(r); }
                if (r->kind == 0 && r->reg == 0x27) { r->val = 1u | 1u << 3; put(r); }
            }
            scale_only = 12;
        }
        if (scale_only && scale_only--) for (int i = 0; i < nr; i++) if (r_[i].kind == 0 && r_[i].reg == 0x25) { r_[i].val = (rnd() & 1) | (rnd() & 1) << 4; put(&r_[i]); }
        const unsigned fmt = rnd() % 8 == 0;
        dl[0] = (uint8_t)(0x90 | fmt); dl[1] = 0; dl[2] = 3; wii_gx_touch(0x80000000u + A_DL + 0x8000, 32);
        w8(0x40); w32(0x80000000u + A_DL + 0x8000); w32(2048);
        send();
    }
    const WiiGxStats* g = wii_gx_stats();
    CHECK(g->state_stale == 0, "%llu of %llu states / plans out of date", (unsigned long long)g->state_stale, (unsigned long long)g->state_checks);
    CHECK(g->state_checks > STEPS / 2 && n_cpu > 1000 && n_gpu > 1000 && g->bad_opcode == 0 && g->dl_unparsed == 0, "%llu checks, %u CPU, %u GPU draws, %u bad, %llu unparsed",
          (unsigned long long)g->state_checks, n_cpu, n_gpu, g->bad_opcode, (unsigned long long)g->dl_unparsed);
    CHECK(not_finite == 0 && g->xf_nonfinite > 1000, "%u NaN / infinite values handed to the GPU, %llu taken as 0", not_finite, (unsigned long long)g->xf_nonfinite);
    CHECK(g->ind_baked + g->ind_bake_hits > 1000, "only %llu baked indirect stages", (unsigned long long)(g->ind_baked + g->ind_bake_hits));
    CHECK(rows_old == 0 && rows_sent > 1000, "%u draws with old matrix rows, %u rows sent", rows_old, rows_sent);
    CHECK(g->tev_kept > 1000 && g->plan_builds < g->state_checks, "nothing was ever kept (%llu TEV maps, %llu plans)", (unsigned long long)g->tev_kept, (unsigned long long)g->plan_builds);
    printf("kept states: %llu draws compared (%u CPU, %u GPU path), %llu TEV maps kept, %llu plans built; %d checks, %d failed\n",
           (unsigned long long)g->state_checks, n_cpu, n_gpu, (unsigned long long)g->tev_kept, (unsigned long long)g->plan_builds, checks, fails);
    wii_gx_shutdown();
    return fails != 0;
}
