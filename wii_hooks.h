/*
 * wii_hooks.h - registry for function-level HLE hooks.
 *
 * A hook replaces one recompiled guest function as a whole: the generated code defines
 *     __attribute__((alias("__imp__sub_X"))) PPC_WEAK_FUNC(sub_X);
 * so a strong `PPC_FUNC(sub_X) { ... }` in a hook file wins at link time, for direct calls and for
 * the indirect-call table alike. The original stays callable as __imp__sub_X.
 *
 * Every hook records the size and FNV-1a hash of the guest code it replaces. wii_hooks_verify()
 * compares them with the loaded DOL, so a hook written for SMNE01 can never silently patch a
 * different build (PAL, Korean, a later revision). Hashes come from `wii_launcher --sig ADDR SIZE`.
 */
#ifndef WII_HOOKS_H
#define WII_HOOKS_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct WiiHook {
    uint32_t    addr;      /* guest address of the replaced function */
    const char* name;      /* SDK name, as identified */
    uint32_t    size;      /* bytes hashed, normally the whole function */
    uint32_t    fnv;       /* FNV-1a 32 of those guest bytes (big-endian, as in memory) */
    const char* note;      /* what the replacement does and why */
    unsigned long long calls;
    struct WiiHook* next;
} WiiHook;

void     wii_hook_register(WiiHook* h);        /* call order does not matter; sorted on demand */
WiiHook* wii_hook_first(void);                 /* registration list, ascending address after verify */
WiiHook* wii_hook_find(uint32_t addr);
size_t   wii_hook_count(void);

uint32_t wii_fnv1a_guest(uint32_t addr, uint32_t size);   /* reads translated guest memory */

/* Returns the number of hooks whose guest bytes do not match; prints each mismatch to log. */
int      wii_hooks_verify(FILE* log);

/* Counts the call; the first call of each hook is reported through this (may be NULL). */
extern void (*wii_hook_first_call)(const WiiHook* h);
void     wii_hook_called(WiiHook* h);

#ifdef __cplusplus
}

struct WiiHookRegistrar {
    explicit WiiHookRegistrar(WiiHook* h) { wii_hook_register(h); }
};

/* What the game's calls arrive at. WII_CTX_REG (wii_ctxreg.h): they come with ctx in a register and no parameters, so a jump in assembly
 * makes it the first parameter; the C++ compiler never sees a function that finds something in a register by itself. */
#include "wii_ctxreg.h"
#ifndef WII_CTX_REG
#define WII_HOOK_BASE base
#define WII_HOOK_ENTRY(ADDR) PPC_FUNC(sub_##ADDR)
#else
#define WII_HOOK_BASE wii_mem1
#ifdef __arm__
#define WII_HOOK_JUMP(ADDR) __asm__("mov r0, r9\n\tb wii_hook_go_" #ADDR)
#else
#define WII_HOOK_JUMP(ADDR) __asm__("movq %r15, %rdi\n\tjmp wii_hook_go_" #ADDR)
#endif
#define WII_HOOK_ENTRY(ADDR)                                                                \
    extern "C" void wii_hook_go_##ADDR(PPCContext& __restrict ctx);                         \
    __attribute__((naked)) PPC_FUNC(sub_##ADDR) { WII_HOOK_JUMP(ADDR); }                    \
    extern "C" void wii_hook_go_##ADDR(PPCContext& __restrict ctx)
#endif

/* Defines a hook. Use inside a TU that includes ppc_recomp_shared.h (or ppc_context.h).
 *   WII_HOOK(801AC180, "__OSInitAudioSystem", 0x1D0, 0x12345678, "why") { ...body using ctx... }
 * The body runs with the guest's registers in ctx; set ctx.r3 for a return value. */
#define WII_HOOK(ADDR, NAME, SIZE, FNV, NOTE)                                              \
    static WiiHook wii_hook_##ADDR = {0x##ADDR##u, NAME, SIZE, FNV, NOTE, 0, nullptr};      \
    static WiiHookRegistrar wii_hook_reg_##ADDR(&wii_hook_##ADDR);                          \
    static void wii_hook_body_##ADDR(PPCContext& __restrict ctx, uint8_t* base);            \
    WII_HOOK_ENTRY(ADDR)                                                                    \
    {                                                                                       \
        WII_HOOK_TRACE(NAME);                                                               \
        wii_hook_called(&wii_hook_##ADDR);                                                  \
        wii_hook_body_##ADDR(ctx, WII_HOOK_BASE);                                           \
    }                                                                                       \
    static void wii_hook_body_##ADDR(PPCContext& __restrict ctx, uint8_t* base)

/* Guest code the runtime calls or relies on without replacing it: verified like a hook, nothing overridden. */
#define WII_VERIFY(ADDR, NAME, SIZE, FNV, NOTE)                                            \
    static WiiHook wii_verify_##ADDR = {0x##ADDR##u, NAME, SIZE, FNV, NOTE, 0, nullptr};    \
    static WiiHookRegistrar wii_verify_reg_##ADDR(&wii_verify_##ADDR)

#ifdef WII_TRACE_H
#define WII_HOOK_TRACE(NAME) WiiTraceFrame wii_trace_frame_("hle:" NAME)
#else
#define WII_HOOK_TRACE(NAME) ((void)0)
#endif
#endif
#endif
