#include "wii_ps.h"
#include "ps_vectors.h"
#include <stdio.h>
#include <stdlib.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; if (fails < 20) printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static uint32_t rng = 0x12345678u;
static uint32_t xs(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

static int is_nan_bits(uint32_t u) { return (u & 0x7F800000u) == 0x7F800000u && (u & 0x007FFFFFu); }
static uint32_t gqr(uint32_t st_type, uint32_t st_scale, uint32_t ld_type, uint32_t ld_scale)
{ return st_type | (st_scale << 8) | (ld_type << 16) | (ld_scale << 24); }
static int same_single(double got, uint32_t expect_bits)
{ return wii_f32_bits((float)got) == expect_bits && (double)(float)got == got; }
static WiiPS mk(uint32_t b0, uint32_t b1) { WiiPS p; p.ps0 = (double)wii_bits_f32(b0); p.ps1 = (double)wii_bits_f32(b1); return p; }

static void check_conv(uint32_t u)
{
    uint64_t d = wii_single_to_double_bits(u);
    CHECK(wii_double_to_single_bits(d) == u);                     /* round trip, every pattern incl. NaN */
    if (!is_nan_bits(u)) CHECK(d == wii_f64_bits((double)wii_bits_f32(u)));  /* matches the host cast */
}

int main(void)
{
    uint8_t* m1 = (uint8_t*)calloc(1, WII_MEM1_MAP_SIZE);
    uint8_t* m2 = (uint8_t*)calloc(1, WII_MEM2_SIZE);
    size_t i; int k;
    wii_mem_init(m1, m2);

    /* 1. format conversions */
    {
        static const uint32_t edge[] = { 0, 0x80000000u, 1, 0x80000001u, 0x007FFFFFu, 0x00800000u, 0x00800001u,
            0x3F800000u, 0xBF800000u, 0x7F7FFFFFu, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7FA00000u, 0xFFA12345u };
        for (i = 0; i < sizeof(edge) / sizeof(edge[0]); i++) check_conv(edge[i]);
        for (i = 0; i < 2000000; i++) check_conv(xs());
        for (i = 0; i < 200000; i++) check_conv(xs() & 0x807FFFFFu);          /* subnormals */
        CHECK(wii_single_to_double_bits(0x7FA00000u) == 0x7FF4000000000000ull); /* signalling NaN stays signalling */
    }

    /* 2. arithmetic against the Python reference */
    for (i = 0; i < sizeof(ps_arith_vec) / sizeof(ps_arith_vec[0]); i++) {
        const uint32_t* v = ps_arith_vec[i];
        WiiPS a = mk(v[0], v[1]), b = mk(v[2], v[3]), c = mk(v[4], v[5]), r[14];
        wii_ps_add(&r[0], &a, &b);        wii_ps_sub(&r[1], &a, &b);
        wii_ps_mul(&r[2], &a, &c);        wii_ps_div(&r[3], &a, &b);
        wii_ps_madd(&r[4], &a, &c, &b);   wii_ps_msub(&r[5], &a, &c, &b);
        wii_ps_nmadd(&r[6], &a, &c, &b);  wii_ps_nmsub(&r[7], &a, &c, &b);
        wii_ps_sum0(&r[8], &a, &c, &b);   wii_ps_sum1(&r[9], &a, &c, &b);
        wii_ps_muls0(&r[10], &a, &c);     wii_ps_muls1(&r[11], &a, &c);
        wii_ps_madds0(&r[12], &a, &c, &b); wii_ps_madds1(&r[13], &a, &c, &b);
        for (k = 0; k < 14; k++) {
            int ok = same_single(r[k].ps0, v[6 + 2 * k]) && same_single(r[k].ps1, v[7 + 2 * k]);
            checks++;
            if (!ok) { fails++; if (fails < 20) printf("FAIL arith vec %u op %d\n", (unsigned)i, k); }
        }
    }

    /* 3. moves, sign ops, select, merges, aliasing */
    {
        WiiPS a = {{1.0}, 2.0}, b = {{3.0}, 4.0}, c = {{5.0}, 6.0}, r, n;
        wii_ps_merge00(&r, &a, &b); CHECK(r.ps0 == 1.0 && r.ps1 == 3.0);
        wii_ps_merge01(&r, &a, &b); CHECK(r.ps0 == 1.0 && r.ps1 == 4.0);
        wii_ps_merge10(&r, &a, &b); CHECK(r.ps0 == 2.0 && r.ps1 == 3.0);
        wii_ps_merge11(&r, &a, &b); CHECK(r.ps0 == 2.0 && r.ps1 == 4.0);
        r = a; wii_ps_merge10(&r, &r, &r); CHECK(r.ps0 == 2.0 && r.ps1 == 1.0);      /* swap in place */
        r = a; wii_ps_add(&r, &r, &r);     CHECK(r.ps0 == 2.0 && r.ps1 == 4.0);
        r = a; wii_ps_madds1(&r, &r, &r, &r); CHECK(r.ps0 == 1.0 * 2.0 + 1.0 && r.ps1 == 2.0 * 2.0 + 2.0);
        r = a; wii_ps_sum0(&r, &r, &c, &r);  CHECK(r.ps0 == 3.0 && r.ps1 == 6.0);
        r = a; wii_ps_sum1(&r, &r, &c, &r);  CHECK(r.ps0 == 5.0 && r.ps1 == 3.0);
        wii_ps_mr(&r, &b);   CHECK(r.ps0 == 3.0 && r.ps1 == 4.0);
        wii_ps_neg(&r, &a);  CHECK(r.ps0 == -1.0 && r.ps1 == -2.0);
        wii_ps_nabs(&r, &a); CHECK(r.ps0 == -1.0 && r.ps1 == -2.0);
        wii_ps_abs(&r, &r);  CHECK(r.ps0 == 1.0 && r.ps1 == 2.0);
        n.ps0 = 0.0; n.ps1 = wii_bits_f64(0x7FF8000000000001ull);
        wii_ps_neg(&r, &n);
        CHECK(wii_f64_bits(r.ps0) == 0x8000000000000000ull);                          /* -0.0 */
        CHECK(wii_f64_bits(r.ps1) == 0xFFF8000000000001ull);                          /* NaN payload kept */
        /* select: >= -0.0 picks c, negative or NaN picks b */
        n.ps0 = -0.0; n.ps1 = -1.0; wii_ps_sel(&r, &n, &c, &b); CHECK(r.ps0 == 5.0 && r.ps1 == 4.0);
        n.ps0 = wii_bits_f64(0x7FF8000000000000ull); n.ps1 = 0.5;
        wii_ps_sel(&r, &n, &c, &b); CHECK(r.ps0 == 3.0 && r.ps1 == 6.0);
        /* nmadd leaves NaN sign alone */
        n.ps0 = n.ps1 = wii_bits_f64(0x7FF8000000000000ull);
        wii_ps_nmadd(&r, &n, &a, &b); CHECK(r.ps0 != r.ps0 && !(wii_f64_bits(r.ps0) >> 63));
        /* compare */
        CHECK(wii_ps_cmp(1.0, 2.0) == 8 && wii_ps_cmp(2.0, 1.0) == 4 && wii_ps_cmp(1.0, 1.0) == 2);
        CHECK(wii_ps_cmp(n.ps0, 1.0) == 1 && wii_ps_cmp(0.0, -0.0) == 2);
        /* reciprocal estimates: exact for powers of two */
        r.ps0 = 4.0; r.ps1 = 0.25; wii_ps_res(&r, &r);    CHECK(r.ps0 == 0.25 && r.ps1 == 4.0);
        r.ps0 = 4.0; r.ps1 = 0.25; wii_ps_rsqrte(&r, &r); CHECK(r.ps0 == 0.5 && r.ps1 == 2.0);
        wii_ps_fill(&r, 7.0); CHECK(r.ps0 == 7.0 && r.ps1 == 7.0);
    }

    /* 4. quantized load/store, hand-written cases */
    {
        WiiPS p = {{1.5}, -2.25}, r;
        uint32_t ea = 0x80010000u;
        wii_psq_store(&p, ea, 0, gqr(WII_Q_FLOAT, 0, WII_Q_FLOAT, 0));
        CHECK(m1[0x10000] == 0x3F && m1[0x10001] == 0xC0 && m1[0x10004] == 0xC0 && m1[0x10005] == 0x10);
        wii_psq_load(&r, ea, 0, gqr(0, 0, WII_Q_FLOAT, 0)); CHECK(r.ps0 == 1.5 && r.ps1 == -2.25);
        wii_psq_load(&r, ea, 1, gqr(0, 0, WII_Q_FLOAT, 0)); CHECK(r.ps0 == 1.5 && r.ps1 == 1.0);
        /* W=1 writes one value only */
        memset(m1 + 0x10100, 0xEE, 16);
        wii_psq_store(&p, 0x80010100u, 1, gqr(WII_Q_FLOAT, 0, 0, 0));
        CHECK(m1[0x10100] == 0x3F && m1[0x10104] == 0xEE);
        /* u8: clamp high, clamp low, truncate */
        p.ps0 = 300.7; p.ps1 = -5.0; wii_psq_store(&p, 0x80010200u, 0, gqr(WII_Q_U8, 0, 0, 0));
        CHECK(m1[0x10200] == 255 && m1[0x10201] == 0);
        p.ps0 = 3.99; p.ps1 = 0.99; wii_psq_store(&p, 0x80010200u, 0, gqr(WII_Q_U8, 0, 0, 0));
        CHECK(m1[0x10200] == 3 && m1[0x10201] == 0);
        /* s8: clamp both ways, truncation toward zero for negatives */
        p.ps0 = -200.0; p.ps1 = 200.0; wii_psq_store(&p, 0x80010200u, 0, gqr(WII_Q_S8, 0, 0, 0));
        CHECK(m1[0x10200] == 0x80 && m1[0x10201] == 0x7F);
        p.ps0 = -1.9; p.ps1 = 1.9; wii_psq_store(&p, 0x80010200u, 0, gqr(WII_Q_S8, 0, 0, 0));
        CHECK(m1[0x10200] == 0xFF && m1[0x10201] == 0x01);
        /* s16 with scale 8, big-endian bytes, load uses the LOAD fields not the store fields */
        p.ps0 = 1.5; p.ps1 = -1.5; wii_psq_store(&p, 0x80010300u, 0, gqr(WII_Q_S16, 8, WII_Q_U8, 3));
        CHECK(m1[0x10300] == 0x01 && m1[0x10301] == 0x80 && m1[0x10302] == 0xFE && m1[0x10303] == 0x80);
        wii_psq_load(&r, 0x80010300u, 0, gqr(WII_Q_U8, 3, WII_Q_S16, 8)); CHECK(r.ps0 == 1.5 && r.ps1 == -1.5);
        /* negative scale: 63 means 2^-1 */
        p.ps0 = 10.0; p.ps1 = 20.0; wii_psq_store(&p, 0x80010400u, 0, gqr(WII_Q_U16, 63, 0, 0));
        CHECK(wii_load_u16(0x80010400u) == 5 && wii_load_u16(0x80010402u) == 10);
        wii_psq_load(&r, 0x80010400u, 0, gqr(0, 0, WII_Q_U16, 63)); CHECK(r.ps0 == 10.0 && r.ps1 == 20.0);
        /* sign extension on load */
        m1[0x10500] = 0xFF; m1[0x10501] = 0x80;
        wii_psq_load(&r, 0x80010500u, 0, gqr(0, 0, WII_Q_S8, 0)); CHECK(r.ps0 == -1.0 && r.ps1 == -128.0);
        wii_psq_load(&r, 0x80010500u, 0, gqr(0, 0, WII_Q_U8, 0)); CHECK(r.ps0 == 255.0 && r.ps1 == 128.0);
        /* NaN to integer does not crash */
        p.ps0 = p.ps1 = wii_bits_f64(0x7FF8000000000000ull);
        wii_psq_store(&p, 0x80010600u, 0, gqr(WII_Q_S16, 0, 0, 0)); CHECK(wii_load_u16(0x80010600u) == 0);
        /* works in MEM2 */
        p.ps0 = 2.0; p.ps1 = 3.0; wii_psq_store(&p, 0x90000100u, 0, gqr(WII_Q_FLOAT, 0, 0, 0));
        wii_psq_load(&r, 0x90000100u, 0, 0); CHECK(r.ps0 == 2.0 && r.ps1 == 3.0);
        /* dcbz clears the whole 32-byte line containing the address */
        memset(m1 + 0x10700, 0xAA, 96); wii_dcbz(0x80010725u);
        CHECK(m1[0x1071F] == 0xAA && m1[0x10720] == 0 && m1[0x1073F] == 0 && m1[0x10740] == 0xAA);
    }

    /* 5. quantization against the Python reference */
    for (i = 0; i < sizeof(ps_store_vec) / sizeof(ps_store_vec[0]); i++) {
        const uint32_t* v = ps_store_vec[i];
        WiiPS p = mk(v[2], v[2]); uint32_t got;
        wii_psq_store(&p, 0x80020000u, 1, gqr(v[0], v[1], 0, 0));
        got = wii_q_size(v[0]) == 1 ? wii_load_u8(0x80020000u) : wii_load_u16(0x80020000u);
        checks++;
        if (got != v[3]) { fails++; if (fails < 20) printf("FAIL store vec %u: type %u scale %u got %X want %X\n", (unsigned)i, v[0], v[1], got, v[3]); }
    }
    for (i = 0; i < sizeof(ps_load_vec) / sizeof(ps_load_vec[0]); i++) {
        const uint32_t* v = ps_load_vec[i];
        WiiPS r;
        if (wii_q_size(v[0]) == 1) wii_store_u8(0x80020000u, (uint8_t)v[2]); else wii_store_u16(0x80020000u, (uint16_t)v[2]);
        wii_psq_load(&r, 0x80020000u, 1, gqr(0, 0, v[0], v[1]));
        checks++;
        if (!same_single(r.ps0, v[3]) || r.ps1 != 1.0) { fails++; if (fails < 20) printf("FAIL load vec %u\n", (unsigned)i); }
    }

    /* 6. the hot forms (tools/hot_inline.py) give the same bytes and bits as the plain ones: all GQR types incl.
     *    invalid 1-3, random scales and values (NaN, inf, subnormal included), w = 0/1, MEM1, MEM1 end, MEM2 */
    {
        unsigned bad = 0, k;
        for (k = 0; k < 40000; k++) {
            const uint32_t t = xs() & 7, sc = xs() & 63, w = xs() & 1;
            const uint32_t a = (k % 3 == 0) ? 0x90100000u + (xs() & 0xFF0) : (k % 3 == 1) ? 0x80030000u + (xs() & 0xFF0)
                             : 0x80000000u + WII_MEM1_MAP_SIZE - 0x40 + (xs() & 0x30), b = a + 8;   /* same region */
            const uint64_t old = ((uint64_t)xs() << 32) | xs();   /* invalid types store nothing: same old bytes */
            wii_store_u64(a, old); wii_store_u64(b, old);
            const uint32_t t2 = (k & 4) ? WII_Q_FLOAT : t;                  /* half the cases on the float fast path */
            WiiPS p = mk(xs(), (k & 8) ? (xs() & 0x807FFFFFu) : xs()), r1, r2;  /* (k & 8): ps1 subnormal or zero */
            wii_psq_store(&p, a, (int)w, gqr(t2, sc, 0, 0));
            wii_psq_store_inl(&p, b, (int)w, gqr(t2, sc, 0, 0));
            if (wii_load_u64(a) != wii_load_u64(b)) bad++;
            wii_store_u32(a + 4, (k & 16) ? (xs() & 0x807FFFFFu) : xs());  /* subnormal singles for the loads */
            wii_psq_load(&r1, a, (int)w, gqr(0, 0, t2, sc));
            wii_psq_load_inl(&r2, a, (int)w, gqr(0, 0, t2, sc));
            if (wii_f64_bits(r1.ps0) != wii_f64_bits(r2.ps0) || wii_f64_bits(r1.ps1) != wii_f64_bits(r2.ps1)) bad++;
        }
        checks++; if (bad) { fails++; printf("FAIL psq hot form differs from plain in %u of 40000 cases\n", bad); }
        /* single -> double: every value with exponent 0 or 255 (both signs), then 4 M random */
        bad = 0;
        for (k = 0; k < (1u << 24); k++) {
            const uint32_t u0 = ((k >> 23) << 31) | (k & 0x7FFFFFu), u1 = u0 | 0x7F800000u;
            if (wii_single_to_double_bits_hot(u0) != wii_single_to_double_bits(u0)) bad++;
            if (wii_single_to_double_bits_hot(u1) != wii_single_to_double_bits(u1)) bad++;
        }
        for (k = 0; k < 4000000; k++) { const uint32_t u = xs(); if (wii_single_to_double_bits_hot(u) != wii_single_to_double_bits(u)) bad++; }
        checks++; if (bad) { fails++; printf("FAIL single_to_double_bits_hot differs in %u values\n", bad); }
        for (i = 0; i < sizeof(ps_store_vec) / sizeof(ps_store_vec[0]); i++) {
            const uint32_t* v = ps_store_vec[i];
            WiiPS p = mk(v[2], v[2]); uint32_t got;
            wii_psq_store_inl(&p, 0x80020000u, 1, gqr(v[0], v[1], 0, 0));
            got = wii_q_size(v[0]) == 1 ? wii_load_u8(0x80020000u) : wii_load_u16(0x80020000u);
            checks++; if (got != v[3]) { fails++; if (fails < 20) printf("FAIL hot store vec %u\n", (unsigned)i); }
        }
        for (i = 0; i < sizeof(ps_load_vec) / sizeof(ps_load_vec[0]); i++) {
            const uint32_t* v = ps_load_vec[i];
            WiiPS r;
            if (wii_q_size(v[0]) == 1) wii_store_u8(0x80020000u, (uint8_t)v[2]); else wii_store_u16(0x80020000u, (uint16_t)v[2]);
            wii_psq_load_inl(&r, 0x80020000u, 1, gqr(0, 0, v[0], v[1]));
            checks++; if (!same_single(r.ps0, v[3]) || r.ps1 != 1.0) { fails++; if (fails < 20) printf("FAIL hot load vec %u\n", (unsigned)i); }
        }
    }

    /* the quick integer path = the general one: every type, scale, W; RAM, locked cache, a pair across a region's end */
    for (i = 0; i < 600000; i++) {
        static const uint32_t where[] = { 0x80020000u, 0x90020000u, 0xE0000100u, 0xC0020000u };
        const uint32_t a = where[xs() & 3] + (xs() & 63), g = gqr(0, 0, xs() & 7, xs() & 63), w = xs() & 1;
        if (!(i & 7)) wii_store_u32(a, xs());
        WiiPS r, q; r.ps0 = r.ps1 = 5.0; q.ps0 = q.ps1 = 7.0;
        wii_psq_load(&r, a, (int)w, g); wii_psq_load_q(&q, a, (int)w, g);
        checks++; if (memcmp(&r, &q, sizeof r)) { fails++; if (fails < 20) printf("FAIL psq_load_q ea %08X gqr %08X w %u\n", a, g, w); }
    }

    printf("%d checks, %d failed\n", checks, fails);
    free(m1); free(m2);
    return fails ? 1 : 0;
}
