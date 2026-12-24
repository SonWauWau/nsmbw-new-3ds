/*
 * wii_ctxreg.h - how the recompiled functions get at the guest's registers (PPCContext), and how the runtime calls them (2026-12-23).
 *
 * Normally: void sub_X(PPCContext& ctx, uint8_t* base). Every call passes two pointers that never change while a guest thread runs.
 * WII_CTX_REG (the 3DS build of ppc_opt/): void sub_X(). The recompiled files keep the address of ctx in one processor register all the time
 * (r9 on the ARM; r15 on x86-64, for the test on the PC, g++ only) and need no base (WII_FLAT_RAM). The C runtime does not know about it: r9 is
 * a register every C function gives back unchanged, so it is still right after a call into the runtime. Two ways lead across the border:
 *   runtime -> game   wii_call_guest(function, ctx, base): puts ctx into the register, calls, puts the old value back (wii_ctxreg.c)
 *   game -> hook      WII_HOOK (wii_hooks.h) makes a small entry that hands the register over as the first parameter
 * tools/ppc_opt.py writes WII_CX where a call goes through ctx, and fast_sub_X(...) (WII_FN) where the arguments are parameters.
 */
#ifndef WII_CTXREG_H
#define WII_CTXREG_H
#include <stdint.h>
#if defined(WII_CTX_REG) && !defined(__arm__) && !defined(__x86_64__)
#error "WII_CTX_REG: no register chosen for this processor"
#endif
#ifdef __arm__
#define WII_CTX_REGNAME "r9"
#else
#define WII_CTX_REGNAME "r15"
#endif

#ifdef __cplusplus
struct PPCContext;
#ifdef WII_CTX_REG
#ifndef WII_FLAT_RAM
#error "WII_CTX_REG needs WII_FLAT_RAM: the functions get no base"
#endif
extern "C" void wii_guest_enter(void (*f)(), PPCContext* ctx);
static inline void wii_call_guest(void (*f)(), PPCContext& ctx, uint8_t*) { wii_guest_enter(f, &ctx); }
#define WII_CX
#define WII_CX_
#define WII_CXP
#define WII_CXP_
#else
static inline void wii_call_guest(void (*f)(PPCContext& __restrict, uint8_t*), PPCContext& ctx, uint8_t* base) { f(ctx, base); }
#define WII_CX ctx, base
#define WII_CX_ ctx, base,
#define WII_CXP PPCContext& __restrict ctx, uint8_t* base
#define WII_CXP_ PPCContext& __restrict ctx, uint8_t* base,
#endif

#ifdef WII_RECOMPILED                          /* the files tools/ppc_opt.py writes */
#define WII_FN(type, name, params) extern "C" type fast_##name params
#define WII_FN_INL(type, name, params) static inline __attribute__((always_inline)) type inl_##name params
#define WII_CTX_ENTRY(name) PPC_FUNC_IMPL(__imp__##name)
#define WII_CALL_PTR(x) ((PPCFunc*)wii_func_lookup((uint32_t)(x)))(WII_CX)
#ifdef WII_CTX_REG
#ifdef __clang__
#error "WII_CTX_REG needs g++: clang has no global register variables"
#endif
register PPCContext* wii_ctx_reg __asm__(WII_CTX_REGNAME);
#define ctx (*wii_ctx_reg)
#endif
#endif
#endif
#endif
