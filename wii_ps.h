/*
 * wii_ps.h - Broadway/Gekko paired-single runtime for a static recompiler.
 * Header-only, C11 and C++. Needs wii_mem.h and libm. Do NOT build with -ffast-math.
 *
 * Model
 *   Every FPR is a pair: ps0 (also the normal scalar/double value) and ps1.
 *   Both slots are kept as doubles that hold single-precision values after any ps op.
 *   Scalar rules the recompiler has to follow for the other FP instructions:
 *     - single-precision results (fadds, fmuls, frsp, lfs, ...) go to BOTH slots: wii_ps_fill()
 *     - double-precision results (fadd, lfd, ...) only replace ps0
 *
 * Quantized load/store (psq_l, psq_lu, psq_lx, psq_lux, psq_st, psq_stu, psq_stx, psq_stux)
 *   The recompiler computes the effective address and does the rA update itself, then calls
 *   wii_psq_load / wii_psq_store with the W bit and the VALUE of GQR[I] (SPR 912 + I).
 *
 * Accuracy notes
 *   - ps_res / ps_rsqrte use 1/x and 1/sqrt(x). Real hardware uses lookup tables, so the low
 *     bits can differ from a console or Dolphin.
 *   - ps_mul family does not model the hardware quirk that rounds operand C to 25 bits. It
 *     only matters when a double-precision value is fed into a paired-single multiply.
 *   - FPSCR exception flags are not updated.
 *   - Define WII_PS_FAST_MADD to use a*c+b instead of fma(). Much faster on CPUs without a
 *     fused multiply-add (3DS ARM11), at the cost of rare 1-ulp differences.
 */
#ifndef WII_PS_H
#define WII_PS_H

#include <math.h>
#include <stdint.h>
#include <string.h>
#include "wii_mem.h"

/* GCC (devkitARM, the 3DS compiler) has no clang rotate builtins, but the generated code uses them for
 * rlwinm/rlwnm/rotlw (19817 sites). Same meaning: rotate left by n mod width. GCC turns this into one ROR.
 * ppc_context.h already maps __builtin_debugtrap for non-clang; __builtin_assume is only used under __clang__. */
#if !defined(__clang__) && !defined(__builtin_rotateleft32)
static inline uint32_t wii_rotl32(uint32_t x, uint32_t n) { n &= 31; return (x << n) | (x >> ((32 - n) & 31)); }
static inline uint64_t wii_rotl64(uint64_t x, uint32_t n) { n &= 63; return (x << n) | (x >> ((64 - n) & 63)); }
#define __builtin_rotateleft32(x, n) wii_rotl32((uint32_t)(x), (uint32_t)(n))
#define __builtin_rotateleft64(x, n) wii_rotl64((uint64_t)(x), (uint32_t)(n))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/*
 * One FPR. ps0 is aliased as f64/u64/s64/u32/s32 so XenonRecomp's existing scalar FP code
 * (ctx.f1.f64, ctx.f1.u64, stfiwx's ctx.f1.u32 ...) keeps compiling when PPCContext's
 * `PPCRegister f0..f31` become `WiiPS f0..f31`. u32/s32 alias the low half: little-endian hosts only.
 */
typedef struct {
    union { double ps0; double f64; uint64_t u64; int64_t s64; uint32_t u32; int32_t s32; };
    double ps1;
} WiiPS;

/* ---- bit casts ---- */
static inline uint64_t wii_f64_bits(double d)   { uint64_t u; memcpy(&u, &d, 8); return u; }
static inline double   wii_bits_f64(uint64_t u) { double d;   memcpy(&d, &u, 8); return d; }
static inline uint32_t wii_f32_bits(float f)    { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline float    wii_bits_f32(uint32_t u) { float f;    memcpy(&f, &u, 4); return f; }

/* Round a double result to single precision, keep it in a double slot. */
static inline double wii_force_single(double x) { return (double)(float)x; }

static inline void wii_ps_fill(WiiPS* d, double v) { d->ps0 = v; d->ps1 = v; }

/*
 * PowerPC single<->double format conversions used by lfs/stfs and float psq access.
 * These are bit conversions, not arithmetic: NaN payloads (incl. signalling NaNs) survive.
 */
static inline uint64_t wii_single_to_double_bits(uint32_t v)
{
    uint64_t x = v;
    uint64_t exp = (x >> 23) & 0xFF;
    uint64_t frac = x & 0x007FFFFF;
    if (exp == 0 && frac != 0) {                     /* subnormal: normalise */
        exp = 1023 - 126;
        do { frac <<= 1; exp -= 1; } while ((frac & 0x00800000) == 0);
        return ((x & 0x80000000u) << 32) | (exp << 52) | ((frac & 0x007FFFFF) << 29);
    } else {
        uint64_t y = (exp > 0 && exp < 255) ? (uint64_t)!(exp >> 7) : (exp >> 7);
        uint64_t z = (y << 61) | (y << 60) | (y << 59);
        return ((x & 0xC0000000u) << 32) | z | ((x & 0x3FFFFFFFu) << 29);
    }
}

static inline uint32_t wii_double_to_single_bits(uint64_t x)
{
    uint32_t exp = (uint32_t)((x >> 52) & 0x7FF);
    if (exp > 896 || (x & 0x7FFFFFFFFFFFFFFFull) == 0) {
        return (uint32_t)(((x >> 32) & 0xC0000000u) | ((x >> 29) & 0x3FFFFFFFu));
    } else if (exp >= 874) {                         /* result is a single subnormal */
        uint32_t t = (uint32_t)(0x80000000u | ((x & 0x000FFFFFFFFFFFFFull) >> 21));
        t = t >> (905 - exp);
        t |= (uint32_t)((x >> 32) & 0x80000000u);
        return t;
    }
    /* too small for a single: result is undefined on hardware */
    return (uint32_t)(((x >> 32) & 0xC0000000u) | ((x >> 29) & 0x3FFFFFFFu));
}

/* ---- GQR fields ---- */
#define WII_GQR_ST_TYPE(g)   ((uint32_t)(g) & 7u)
#define WII_GQR_ST_SCALE(g)  (((uint32_t)(g) >> 8) & 0x3Fu)
#define WII_GQR_LD_TYPE(g)   (((uint32_t)(g) >> 16) & 7u)
#define WII_GQR_LD_SCALE(g)  (((uint32_t)(g) >> 24) & 0x3Fu)

enum { WII_Q_FLOAT = 0, WII_Q_U8 = 4, WII_Q_U16 = 5, WII_Q_S8 = 6, WII_Q_S16 = 7 };

/* 6-bit scale is a signed exponent: 0..31 -> 0..31, 32..63 -> -32..-1 */
static inline int   wii_q_exp(uint32_t scale) { return scale < 32 ? (int)scale : (int)scale - 64; }
static inline float wii_pow2f(int e)          { return wii_bits_f32((uint32_t)(127 + e) << 23); }

static inline uint32_t wii_q_size(uint32_t type)
{
    switch (type) {
    case WII_Q_FLOAT:            return 4;
    case WII_Q_U8: case WII_Q_S8:   return 1;
    case WII_Q_U16: case WII_Q_S16: return 2;
    default:                     return 0;   /* types 1-3 are invalid */
    }
}

static inline double wii_psq_load_one(uint32_t ea, uint32_t type, uint32_t scale)
{
    float m = wii_pow2f(-wii_q_exp(scale));
    switch (type) {
    case WII_Q_FLOAT: return wii_bits_f64(wii_single_to_double_bits(wii_load_u32(ea)));
    case WII_Q_U8:    return (double)((float)wii_load_u8(ea) * m);
    case WII_Q_U16:   return (double)((float)wii_load_u16(ea) * m);
    case WII_Q_S8:    return (double)((float)(int8_t)wii_load_u8(ea) * m);
    case WII_Q_S16:   return (double)((float)(int16_t)wii_load_u16(ea) * m);
    default:          return 0.0;            /* invalid type: undefined on hardware */
    }
}

/* w = the instruction's W bit: 1 loads a single value and sets ps1 to 1.0 */
static inline void wii_psq_load(WiiPS* d, uint32_t ea, int w, uint32_t gqr)
{
    uint32_t type = WII_GQR_LD_TYPE(gqr), scale = WII_GQR_LD_SCALE(gqr);
    double p0 = wii_psq_load_one(ea, type, scale);
    double p1 = w ? 1.0 : wii_psq_load_one(ea + wii_q_size(type), type, scale);
    d->ps0 = p0; d->ps1 = p1;
}

static inline int32_t wii_q_clamp(float f, float lo, float hi)
{
    if (f != f) return 0;                    /* NaN: undefined on hardware, pick 0 */
    if (f < lo) f = lo;
    if (f > hi) f = hi;
    return (int32_t)f;                       /* truncates toward zero */
}

static inline void wii_psq_store_one(double v, uint32_t ea, uint32_t type, uint32_t scale)
{
    float f;
    if (type == WII_Q_FLOAT) { wii_store_u32(ea, wii_double_to_single_bits(wii_f64_bits(v))); return; }
    f = (float)v * wii_pow2f(wii_q_exp(scale));
    switch (type) {
    case WII_Q_U8:  wii_store_u8 (ea, (uint8_t) wii_q_clamp(f, 0.0f, 255.0f)); break;
    case WII_Q_U16: wii_store_u16(ea, (uint16_t)wii_q_clamp(f, 0.0f, 65535.0f)); break;
    case WII_Q_S8:  wii_store_u8 (ea, (uint8_t) wii_q_clamp(f, -128.0f, 127.0f)); break;
    case WII_Q_S16: wii_store_u16(ea, (uint16_t)wii_q_clamp(f, -32768.0f, 32767.0f)); break;
    default: break;                          /* invalid type: nothing stored */
    }
}

static inline void wii_psq_store(const WiiPS* s, uint32_t ea, int w, uint32_t gqr)
{
    uint32_t type = WII_GQR_ST_TYPE(gqr), scale = WII_GQR_ST_SCALE(gqr);
    wii_psq_store_one(s->ps0, ea, type, scale);
    if (!w) wii_psq_store_one(s->ps1, ea + wii_q_size(type), type, scale);
}

/*
 * Hot forms (tools/hot_inline.py, hot_functions.txt only), same results as the plain ones: the float case inline
 * (wii_load/store_u32_hot, subnormal singles out of line), quantized GQR types out of line (one copy per file).
 */
static __attribute__((noinline, unused)) uint64_t wii_s2d_subnormal(uint32_t v) { return wii_single_to_double_bits(v); }
static inline __attribute__((always_inline)) uint64_t wii_single_to_double_bits_hot(uint32_t v)
{
    if (__builtin_expect((v & 0x7F800000u) == 0 && (v & 0x007FFFFFu) != 0, 0)) return wii_s2d_subnormal(v);
    const uint64_t x = v, exp = (x >> 23) & 0xFF;     /* the non-subnormal branch of wii_single_to_double_bits */
    const uint64_t y = (exp > 0 && exp < 255) ? (uint64_t)!(exp >> 7) : (exp >> 7);
    const uint64_t z = (y << 61) | (y << 60) | (y << 59);
    return ((x & 0xC0000000u) << 32) | z | ((x & 0x3FFFFFFFu) << 29);
}
/* the integer formats from plain memory without the per-half detour; everything else as above. Same values. */
static __attribute__((noinline, unused)) void wii_psq_load_q(WiiPS* d, uint32_t ea, int w, uint32_t gqr)
{
    const uint32_t type = WII_GQR_LD_TYPE(gqr);
    const uint8_t* p;
    int32_t a, b = 0;
    if (type < WII_Q_U8 || !(p = wii_translate(ea, (w ? 1u : 2u) << (type & 1)))) { wii_psq_load(d, ea, w, gqr); return; }
    switch (type) {
    case WII_Q_U8:  a = p[0]; if (!w) b = p[1]; break;
    case WII_Q_S8:  a = (int8_t)p[0]; if (!w) b = (int8_t)p[1]; break;
    case WII_Q_U16: a = p[0] << 8 | p[1]; if (!w) b = p[2] << 8 | p[3]; break;
    default:        a = (int16_t)(p[0] << 8 | p[1]); if (!w) b = (int16_t)(p[2] << 8 | p[3]); break;
    }
    const float m = wii_pow2f(-wii_q_exp(WII_GQR_LD_SCALE(gqr)));
    d->ps0 = (double)((float)a * m);
    d->ps1 = w ? 1.0 : (double)((float)b * m);
}
static __attribute__((noinline, unused)) void wii_psq_store_q(const WiiPS* s, uint32_t ea, int w, uint32_t gqr) { wii_psq_store(s, ea, w, gqr); }
static inline __attribute__((always_inline)) void wii_psq_load_inl(WiiPS* d, uint32_t ea, int w, uint32_t gqr)
{
    if (__builtin_expect(WII_GQR_LD_TYPE(gqr) == WII_Q_FLOAT, 1)) {          /* scale does not apply to floats */
        double p0 = wii_bits_f64(wii_single_to_double_bits_hot(wii_load_u32_hot(ea)));
        double p1 = w ? 1.0 : wii_bits_f64(wii_single_to_double_bits_hot(wii_load_u32_hot(ea + 4)));
        d->ps0 = p0; d->ps1 = p1;
        return;
    }
    wii_psq_load_q(d, ea, w, gqr);
}
static inline __attribute__((always_inline)) void wii_psq_store_inl(const WiiPS* s, uint32_t ea, int w, uint32_t gqr)
{
    if (__builtin_expect(WII_GQR_ST_TYPE(gqr) == WII_Q_FLOAT, 1)) {
        wii_store_u32_hot(ea, wii_double_to_single_bits(wii_f64_bits(s->ps0)));
        if (!w) wii_store_u32_hot(ea + 4, wii_double_to_single_bits(wii_f64_bits(s->ps1)));
        return;
    }
    wii_psq_store_q(s, ea, w, gqr);
}

/* dcbz and dcbz_l: Broadway cache lines are 32 bytes */
static inline void wii_dcbz(uint32_t ea)
{
    uint8_t* h = wii_translate(ea & ~31u, 32);
    if (h) memset(h, 0, 32);
}

/* ---- arithmetic. Every function is safe when d aliases a, b or c. ---- */
#ifdef WII_PS_FAST_MADD
#  define WII_PS_FMA(a, c, b) ((a) * (c) + (b))
#else
#  define WII_PS_FMA(a, c, b) fma((a), (c), (b))
#endif

static inline double wii_ps_neg1(double x)  { return wii_bits_f64(wii_f64_bits(x) ^ 0x8000000000000000ull); }
static inline double wii_ps_abs1(double x)  { return wii_bits_f64(wii_f64_bits(x) & 0x7FFFFFFFFFFFFFFFull); }
static inline double wii_ps_nabs1(double x) { return wii_bits_f64(wii_f64_bits(x) | 0x8000000000000000ull); }
static inline double wii_ps_nneg(double x)  { return (x != x) ? x : -x; }   /* negate, NaN untouched */

static inline double wii_ps_madd1 (double a, double c, double b) { return wii_force_single(WII_PS_FMA(a, c, b)); }
static inline double wii_ps_msub1 (double a, double c, double b) { return wii_force_single(WII_PS_FMA(a, c, -b)); }
static inline double wii_ps_nmadd1(double a, double c, double b) { return wii_ps_nneg(wii_ps_madd1(a, c, b)); }
static inline double wii_ps_nmsub1(double a, double c, double b) { return wii_ps_nneg(wii_ps_msub1(a, c, b)); }

#define WII_PS_SET(d, x, y) do { double wii_t0 = (x), wii_t1 = (y); (d)->ps0 = wii_t0; (d)->ps1 = wii_t1; } while (0)

static inline void wii_ps_add(WiiPS* d, const WiiPS* a, const WiiPS* b)
{ WII_PS_SET(d, wii_force_single(a->ps0 + b->ps0), wii_force_single(a->ps1 + b->ps1)); }
static inline void wii_ps_sub(WiiPS* d, const WiiPS* a, const WiiPS* b)
{ WII_PS_SET(d, wii_force_single(a->ps0 - b->ps0), wii_force_single(a->ps1 - b->ps1)); }
static inline void wii_ps_mul(WiiPS* d, const WiiPS* a, const WiiPS* c)
{ WII_PS_SET(d, wii_force_single(a->ps0 * c->ps0), wii_force_single(a->ps1 * c->ps1)); }
static inline void wii_ps_div(WiiPS* d, const WiiPS* a, const WiiPS* b)
{ WII_PS_SET(d, wii_force_single(a->ps0 / b->ps0), wii_force_single(a->ps1 / b->ps1)); }

static inline void wii_ps_madd(WiiPS* d, const WiiPS* a, const WiiPS* c, const WiiPS* b)
{ WII_PS_SET(d, wii_ps_madd1(a->ps0, c->ps0, b->ps0), wii_ps_madd1(a->ps1, c->ps1, b->ps1)); }
static inline void wii_ps_msub(WiiPS* d, const WiiPS* a, const WiiPS* c, const WiiPS* b)
{ WII_PS_SET(d, wii_ps_msub1(a->ps0, c->ps0, b->ps0), wii_ps_msub1(a->ps1, c->ps1, b->ps1)); }
static inline void wii_ps_nmadd(WiiPS* d, const WiiPS* a, const WiiPS* c, const WiiPS* b)
{ WII_PS_SET(d, wii_ps_nmadd1(a->ps0, c->ps0, b->ps0), wii_ps_nmadd1(a->ps1, c->ps1, b->ps1)); }
static inline void wii_ps_nmsub(WiiPS* d, const WiiPS* a, const WiiPS* c, const WiiPS* b)
{ WII_PS_SET(d, wii_ps_nmsub1(a->ps0, c->ps0, b->ps0), wii_ps_nmsub1(a->ps1, c->ps1, b->ps1)); }

static inline void wii_ps_sum0(WiiPS* d, const WiiPS* a, const WiiPS* c, const WiiPS* b)
{ WII_PS_SET(d, wii_force_single(a->ps0 + b->ps1), wii_force_single(c->ps1)); }
static inline void wii_ps_sum1(WiiPS* d, const WiiPS* a, const WiiPS* c, const WiiPS* b)
{ WII_PS_SET(d, wii_force_single(c->ps0), wii_force_single(a->ps0 + b->ps1)); }

static inline void wii_ps_muls0(WiiPS* d, const WiiPS* a, const WiiPS* c)
{ WII_PS_SET(d, wii_force_single(a->ps0 * c->ps0), wii_force_single(a->ps1 * c->ps0)); }
static inline void wii_ps_muls1(WiiPS* d, const WiiPS* a, const WiiPS* c)
{ WII_PS_SET(d, wii_force_single(a->ps0 * c->ps1), wii_force_single(a->ps1 * c->ps1)); }
static inline void wii_ps_madds0(WiiPS* d, const WiiPS* a, const WiiPS* c, const WiiPS* b)
{ WII_PS_SET(d, wii_ps_madd1(a->ps0, c->ps0, b->ps0), wii_ps_madd1(a->ps1, c->ps0, b->ps1)); }
static inline void wii_ps_madds1(WiiPS* d, const WiiPS* a, const WiiPS* c, const WiiPS* b)
{ WII_PS_SET(d, wii_ps_madd1(a->ps0, c->ps1, b->ps0), wii_ps_madd1(a->ps1, c->ps1, b->ps1)); }

static inline void wii_ps_neg (WiiPS* d, const WiiPS* b) { WII_PS_SET(d, wii_ps_neg1(b->ps0),  wii_ps_neg1(b->ps1)); }
static inline void wii_ps_abs (WiiPS* d, const WiiPS* b) { WII_PS_SET(d, wii_ps_abs1(b->ps0),  wii_ps_abs1(b->ps1)); }
static inline void wii_ps_nabs(WiiPS* d, const WiiPS* b) { WII_PS_SET(d, wii_ps_nabs1(b->ps0), wii_ps_nabs1(b->ps1)); }
static inline void wii_ps_mr  (WiiPS* d, const WiiPS* b) { WII_PS_SET(d, b->ps0, b->ps1); }

/* approximations, see accuracy notes */
static inline void wii_ps_res(WiiPS* d, const WiiPS* b)
{ WII_PS_SET(d, wii_force_single(1.0 / b->ps0), wii_force_single(1.0 / b->ps1)); }
static inline void wii_ps_rsqrte(WiiPS* d, const WiiPS* b)
{ WII_PS_SET(d, wii_force_single(1.0 / sqrt(b->ps0)), wii_force_single(1.0 / sqrt(b->ps1))); }

/* d = (a >= -0.0) ? c : b, per slot. NaN in a selects b. */
static inline void wii_ps_sel(WiiPS* d, const WiiPS* a, const WiiPS* c, const WiiPS* b)
{ WII_PS_SET(d, a->ps0 >= -0.0 ? c->ps0 : b->ps0, a->ps1 >= -0.0 ? c->ps1 : b->ps1); }

static inline void wii_ps_merge00(WiiPS* d, const WiiPS* a, const WiiPS* b) { WII_PS_SET(d, a->ps0, b->ps0); }
static inline void wii_ps_merge01(WiiPS* d, const WiiPS* a, const WiiPS* b) { WII_PS_SET(d, a->ps0, b->ps1); }
static inline void wii_ps_merge10(WiiPS* d, const WiiPS* a, const WiiPS* b) { WII_PS_SET(d, a->ps1, b->ps0); }
static inline void wii_ps_merge11(WiiPS* d, const WiiPS* a, const WiiPS* b) { WII_PS_SET(d, a->ps1, b->ps1); }

/* ps_cmpu0/ps_cmpo0 compare the ps0 slots, ps_cmpu1/ps_cmpo1 the ps1 slots.
 * Returns the 4-bit CR field: 8 = LT, 4 = GT, 2 = EQ, 1 = unordered. */
static inline uint32_t wii_ps_cmp(double a, double b)
{
    if (a != a || b != b) return 1;
    if (a < b) return 8;
    if (a > b) return 4;
    return 2;
}

#ifdef __cplusplus
}
#endif
#endif /* WII_PS_H */
