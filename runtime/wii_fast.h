/*
 * wii_fast.h - guest RAM access for the optimized code (ppc_opt/, WII_FLAT_RAM in wii_mem.h): no range test, no call.
 * tools/ppc_opt.py uses these forms for every access except those whose address comes from a hardware constant
 * (0xC0000000..0xE0FFFFFF) in the same function, and except the functions in fast_checked.txt: those keep the checked
 * wii_load_* / wii_store_*. An access outside guest RAM through a fast form is a host memory fault: on the PC the launcher
 * reserves the whole 4 GB around guest RAM for that, on the 3DS it is a data abort (crash screen with the address).
 * WII_FAST_CHECK (PC only): every access is tested; a miss is reported once per function and done the checked way. Used to
 * find the functions for fast_checked.txt.
 */
#ifndef WII_FAST_H
#define WII_FAST_H
#include "wii_mem.h"
#include "wii_ps.h"
#include "wii_wgpipe.h"
#ifndef WII_FLAT_RAM
#error "ppc_opt/ needs WII_FLAT_RAM"
#endif
#ifdef __cplusplus
extern "C" {
#endif
#define WII_FI static inline __attribute__((always_inline))
/* Alignment 1: GCC must not merge two of them into ldrd / ldm / vldr, those fault on unaligned addresses (the guest may use them).
 * NOT a packed struct: devkitARM's GCC 16.1 makes four ldrb + shifts out of that (8 instructions instead of ldr + rev, found
 * 2026-12-22, a third of all code); test_arm_codegen.sh keeps an eye on it. */
typedef uint16_t WiiU16 __attribute__((aligned(1), may_alias));
typedef uint32_t WiiU32 __attribute__((aligned(1), may_alias));

void wii_fast_miss(uint32_t addr, const char* fn);      /* wii_launcher.cpp */
void wii_fast_odd(uint32_t addr, uint32_t n, const char* fn);

WII_FI uint8_t  wii_r_ld8 (uint32_t a) { return *WII_FLAT_PTR(a); }
WII_FI uint16_t wii_r_ld16(uint32_t a) { return WII_BSWAP16(*(const WiiU16*)WII_FLAT_PTR(a)); }
WII_FI uint32_t wii_r_ld32(uint32_t a) { return WII_BSWAP32(*(const WiiU32*)WII_FLAT_PTR(a)); }
WII_FI uint64_t wii_r_ld64(uint32_t a) { const uint32_t h = wii_r_ld32(a), l = wii_r_ld32(a + 4); return (uint64_t)h << 32 | l; }
WII_FI void wii_r_st8 (uint32_t a, uint8_t v)  { *WII_FLAT_PTR(a) = v; }
WII_FI void wii_r_st16(uint32_t a, uint16_t v) { *(WiiU16*)WII_FLAT_PTR(a) = WII_BSWAP16(v); }
WII_FI void wii_r_st32(uint32_t a, uint32_t v) { *(WiiU32*)WII_FLAT_PTR(a) = WII_BSWAP32(v); }
WII_FI void wii_r_st64(uint32_t a, uint64_t v) { wii_r_st32(a, (uint32_t)(v >> 32)); wii_r_st32(a + 4, (uint32_t)v); }

#ifndef WII_FAST_CHECK
#define wii_f_ld8(a)     wii_r_ld8(a)
#define wii_f_ld16(a)    wii_r_ld16(a)
#define wii_f_ld32(a)    wii_r_ld32(a)
#define wii_f_ld64(a)    wii_r_ld64(a)
#define wii_f_st8(a, v)  wii_r_st8(a, v)
#define wii_f_st16(a, v) wii_r_st16(a, v)
#define wii_f_st32(a, v) wii_r_st32(a, v)
#define wii_f_st64(a, v) wii_r_st64(a, v)
#else
static inline int wii_fast_bad(uint32_t a, uint32_t n, const char* fn)
{
    if (n < 8 ? a & (n - 1) : a & 3) wii_fast_odd(a, n, fn);           /* works on ARMv6, slower; an 8-byte access is two of 4 */
    if (a - 0x80000000u <= WII_RAM_SIZE - n) return 0;
    wii_fast_miss(a, fn); return 1;
}
#define WII_FC_LD(n, b) static inline uint##b##_t wii_c_ld##b(uint32_t a, const char* fn) \
    { return wii_fast_bad(a, n, fn) ? wii_load_u##b(a) : wii_r_ld##b(a); }
#define WII_FC_ST(n, b) static inline void wii_c_st##b(uint32_t a, uint##b##_t v, const char* fn) \
    { if (wii_fast_bad(a, n, fn)) wii_store_u##b(a, v); else wii_r_st##b(a, v); }
WII_FC_LD(1, 8) WII_FC_LD(2, 16) WII_FC_LD(4, 32) WII_FC_LD(8, 64)
WII_FC_ST(1, 8) WII_FC_ST(2, 16) WII_FC_ST(4, 32) WII_FC_ST(8, 64)
#define wii_f_ld8(a)     wii_c_ld8(a, __func__)
#define wii_f_ld16(a)    wii_c_ld16(a, __func__)
#define wii_f_ld32(a)    wii_c_ld32(a, __func__)
#define wii_f_ld64(a)    wii_c_ld64(a, __func__)
#define wii_f_st8(a, v)  wii_c_st8(a, v, __func__)
#define wii_f_st16(a, v) wii_c_st16(a, v, __func__)
#define wii_f_st32(a, v) wii_c_st32(a, v, __func__)
#define wii_f_st64(a, v) wii_c_st64(a, v, __func__)
#endif

/*
 * Floats. lfs / psq_l of a float = the CPU's own single -> double conversion. It differs from the bit conversion in
 * wii_ps.h only for signalling NaNs (get quiet) and, with flush-to-zero (3DS, like the Wii's NI mode), for subnormals
 * (get 0). That matters only when a value that is not a float is copied through an FPR (lfs + stfs): for those copies
 * ppc_opt.py stores the loaded bits themselves.
 */
WII_FI double   wii_f_s2d(uint32_t v) { return (double)wii_bits_f32(v); }
/* psq_st of a float. Every double that holds a single (all results of ps and single instructions) converts exactly. */
WII_FI uint32_t wii_f_d2s(double v) { return wii_f32_bits((float)v); }

/* GX write-gather pipe (stores to 0xCC008000): out of line, wii_mem.c */
void wii_wg_st8 (uint32_t v);
void wii_wg_st16(uint32_t v);
void wii_wg_st32(uint32_t v);
/* A group of them with nothing in between that could see or change the pipe (ppc_opt.py wg_groups): one test for the whole group.
 * g = begin(n, tmp): the pipe's room, or tmp if fewer than n bytes are left; st*(g + offset, v); end(g, n, tmp). */
void wii_wg_put(const uint8_t* p, unsigned n);
WII_FI uint8_t* wii_wgb_begin(uint32_t n, uint8_t* tmp)
{ uint8_t* const p = wii_wg_room.p; return __builtin_expect((uintptr_t)wii_wg_room.lim - (uintptr_t)p >= n, 1) ? p : tmp; }
WII_FI void wii_wgb_st8 (uint8_t* g, uint32_t v) { *g = (uint8_t)v; }
WII_FI void wii_wgb_st16(uint8_t* g, uint32_t v) { *(WiiU16*)g = WII_BSWAP16((uint16_t)v); }
WII_FI void wii_wgb_st32(uint8_t* g, uint32_t v) { *(WiiU32*)g = WII_BSWAP32(v); }
WII_FI void wii_wgb_end(uint8_t* g, uint32_t n, const uint8_t* tmp)
{ if (__builtin_expect(g != tmp, 1)) wii_wg_room.p = g + n; else wii_wg_put(tmp, n); }

/* psq_l of 8 / 16 bit numbers (GQR2..7): the result of wii_psq_load, without its address test and copies.
 * 1 = ps0 (ps1 is 1.0 then), 2 = both. A 16 bit number is exact in a float, so scale 0 needs no float arithmetic. */
static inline double wii_f_psq_n(uint32_t ea, uint32_t type, uint32_t scale)
{
    const int32_t a = type == WII_Q_U8 ? wii_r_ld8(ea) : type == WII_Q_S8 ? (int8_t)wii_r_ld8(ea) : type == WII_Q_U16 ? wii_r_ld16(ea) : (int16_t)wii_r_ld16(ea);
    return scale ? (double)((float)a * wii_pow2f(-wii_q_exp(scale))) : (double)a;
}
static __attribute__((noinline, unused)) double wii_f_psq_l1(uint32_t ea, uint32_t gqr)
{
    const uint32_t type = WII_GQR_LD_TYPE(gqr), scale = WII_GQR_LD_SCALE(gqr);
    switch (type) {
    case WII_Q_U8:  return wii_f_psq_n(ea, WII_Q_U8, scale);
    case WII_Q_S8:  return wii_f_psq_n(ea, WII_Q_S8, scale);
    case WII_Q_U16: return wii_f_psq_n(ea, WII_Q_U16, scale);
    case WII_Q_S16: return wii_f_psq_n(ea, WII_Q_S16, scale);
    default: { WiiPS t; wii_psq_load(&t, ea, 1, gqr); return t.ps0; }
    }
}
static __attribute__((noinline, unused)) WiiPS wii_f_psq_l2(uint32_t ea, uint32_t gqr)
{
    const uint32_t type = WII_GQR_LD_TYPE(gqr), scale = WII_GQR_LD_SCALE(gqr); WiiPS t;
    if (type < WII_Q_U8) { wii_psq_load(&t, ea, 0, gqr); return t; }
    t.ps0 = wii_f_psq_n(ea, type, scale); t.ps1 = wii_f_psq_n(ea + (type & 1 ? 2 : 1), type, scale);
    return t;
}
/* psq_st of one number, any GQR */
static __attribute__((noinline, unused)) void wii_f_psq_s1(double v, uint32_t ea, uint32_t gqr) { wii_psq_store_one(v, ea, WII_GQR_ST_TYPE(gqr), WII_GQR_ST_SCALE(gqr)); }

/* The SDK sets GQR2..5 at start-up (OSInitFastCast) to u8, u16, s8, s16 without a scale and the compiler's casts use nothing else:
 * one compare, then a plain access; any other GQR value goes through the general forms above. Same results bit for bit.
 * wii_f_sat_*: toward zero, too big / too small = the end of the range, NaN = 0, as wii_q_clamp + a cast. ARM's vcvt does the first
 * and the last by itself and stops at the ends of int32; usat / ssat cut the rest. wii_fast_conv_check compares them on the CPU it runs on. */
#define WII_GQR_FAST(type) ((uint32_t)(type) << 16 | (uint32_t)(type))
#if defined(__arm__) && defined(__ARM_FP)
WII_FI int32_t wii_f_cvt(float f) { int32_t r; __asm__("vcvt.s32.f32 %0, %1" : "=t"(r) : "t"(f)); return r; }
WII_FI uint32_t wii_f_sat_u8 (float f) { uint32_t r; __asm__("usat %0, #8, %1"  : "=r"(r) : "r"(wii_f_cvt(f))); return r; }
WII_FI uint32_t wii_f_sat_u16(float f) { uint32_t r; __asm__("usat %0, #16, %1" : "=r"(r) : "r"(wii_f_cvt(f))); return r; }
WII_FI uint32_t wii_f_sat_s8 (float f) { uint32_t r; __asm__("ssat %0, #8, %1"  : "=r"(r) : "r"(wii_f_cvt(f))); return r; }
WII_FI uint32_t wii_f_sat_s16(float f) { uint32_t r; __asm__("ssat %0, #16, %1" : "=r"(r) : "r"(wii_f_cvt(f))); return r; }
#else
WII_FI uint32_t wii_f_sat_u8 (float f) { return (uint32_t)wii_q_clamp(f, 0.0f, 255.0f); }
WII_FI uint32_t wii_f_sat_u16(float f) { return (uint32_t)wii_q_clamp(f, 0.0f, 65535.0f); }
WII_FI uint32_t wii_f_sat_s8 (float f) { return (uint32_t)(int32_t)wii_q_clamp(f, -128.0f, 127.0f); }
WII_FI uint32_t wii_f_sat_s16(float f) { return (uint32_t)(int32_t)wii_q_clamp(f, -32768.0f, 32767.0f); }
#endif
#define WII_FAST_CAST(name, type, bits, ctype) \
WII_FI double wii_f_psq_l1_##name(uint32_t ea, uint32_t gqr) \
{ return __builtin_expect(gqr == WII_GQR_FAST(type), 1) ? (double)(int32_t)(ctype)wii_f_ld##bits(ea) : wii_f_psq_l1(ea, gqr); } \
WII_FI void wii_f_psq_s1_##name(double v, uint32_t ea, uint32_t gqr) \
{ if (__builtin_expect(gqr == WII_GQR_FAST(type), 1)) wii_f_st##bits(ea, (uint##bits##_t)wii_f_sat_##name((float)v)); else wii_f_psq_s1(v, ea, gqr); }
WII_FAST_CAST(u8,  WII_Q_U8,  8,  uint8_t)
WII_FAST_CAST(u16, WII_Q_U16, 16, uint16_t)
WII_FAST_CAST(s8,  WII_Q_S8,  8,  int8_t)
WII_FAST_CAST(s16, WII_Q_S16, 16, int16_t)
/* number of values wii_f_sat_* converts differently from the reference (0 = all right); *n = how many were compared */
static __attribute__((noinline, unused)) unsigned wii_fast_conv_check(unsigned* n)
{
    static const uint32_t edge[] = {0, 0x80000000u, 1, 0x80000001u, 0x3EFFFFFFu, 0x3F000000u, 0x3F7FFFFFu, 0x3F800000u, 0xBF7FFFFFu, 0xBF800000u, 0x42FE0000u, 0x42FEFFFFu, 0x42FF0000u,
        0x43000000u, 0xC2FFFFFFu, 0xC3000000u, 0xC300FFFFu, 0xC3010000u, 0x437F0000u, 0x437F8000u, 0x437FFFFFu, 0x43800000u, 0x46FFFE00u, 0x46FFFF00u, 0x46FFFFFFu, 0x47000000u, 0xC7000000u, 0xC70000FFu,
        0xC7000100u, 0x477FFF00u, 0x477FFFFFu, 0x47800000u, 0x4EFFFFFFu, 0x4F000000u, 0x4F7FFFFFu, 0x4F800000u, 0xCF000000u, 0xCF000001u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x7F800000u, 0xFF800000u, 0x7FC00000u,
        0xFFC00000u, 0x7F800001u, 0x7FFFFFFFu};
    const unsigned ne = sizeof edge / sizeof *edge; unsigned bad = 0; uint32_t x = 2463534242u;
    for (unsigned i = 0; i < 4096; i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        const uint32_t b = i < ne ? edge[i] : i & 1 ? x : (x & 0x807FFFFFu) | (120 + (x >> 23) % 14) << 23;      /* half of them -128..128 k */
        volatile float vf = wii_bits_f32(b); const float f = vf;
        const uint32_t r0 = (uint8_t)wii_q_clamp(f, 0.0f, 255.0f), r1 = (uint16_t)wii_q_clamp(f, 0.0f, 65535.0f), r2 = (uint8_t)(int8_t)wii_q_clamp(f, -128.0f, 127.0f), r3 = (uint16_t)(int16_t)wii_q_clamp(f, -32768.0f, 32767.0f);
        bad += r0 != (uint8_t)wii_f_sat_u8(f) || r1 != (uint16_t)wii_f_sat_u16(f) || r2 != (uint8_t)wii_f_sat_s8(f) || r3 != (uint16_t)wii_f_sat_s16(f);
    }
    if (n) *n = 4096;
    return bad;
}
#ifdef __cplusplus
}
#endif
#endif
