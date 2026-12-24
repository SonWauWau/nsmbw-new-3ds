/*
 * wii_threads.h - guest threads as host fibers, behind OSSaveContext / OSLoadContext.
 *
 * The SDK scheduler (run queues, priorities, mutexes, message queues, OSSleepThread...) stays
 * recompiled guest code. Only its two primitives are replaced, because they cannot be recompiled
 * (register-file tricks and rfi):
 *
 *   OSSaveContext(OSContext* c)  writes the context like the original (r13-r31, r1, r2, CR, LR,
 *                                SRR0 = LR, SRR1 = MSR, CTR, XER, GQR1-7, gpr[3] = 1), binds the
 *                                running fiber to c, returns 0.
 *   OSLoadContext(OSContext* c)  switches to the fiber bound to c. A fiber that was switched away
 *                                resumes by *returning from its own OSLoadContext call*.
 *
 * That shortcut is valid for the SDK's SelectThread: its only OSSaveContext call is
 * `if (OSSaveContext(&cur->context)) return 0;` and after `OSLoadContext(&next->context)` it only
 * does `return next`, which every caller discards. So "OSSaveContext returned 1, SelectThread
 * returns" and "OSLoadContext returned, SelectThread returns" are the same to the guest, and no
 * setjmp/longjmp across frames is needed.
 *
 * A context without a fiber (or whose saved r1/SRR0 changed since the save, e.g. OSCreateThread
 * re-initialised the OSThread) starts a new fiber: registers from the guest OSContext, call SRR0,
 * then call the context's LR (OSExitThread) with the return value, like the real thread start.
 * MSR is loaded from SRR1 on every switch (what rfi does).
 *
 * Exception contexts (state bit 0x2, interrupt return) are not supported yet: stop hook.
 * Fiber stacks: 64 MB each, mmap'd (committed lazily). Implementation: ucontext (Linux host);
 * the 3DS build needs its own small swap routine.
 */
#ifndef WII_THREADS_H
#define WII_THREADS_H
#include <stddef.h>
#include <stdint.h>

/* OSContext layout (RVL SDK) */
enum {
    WII_OSCTX_GPR = 0, WII_OSCTX_CR = 128, WII_OSCTX_LR = 132, WII_OSCTX_CTR = 136, WII_OSCTX_XER = 140,
    WII_OSCTX_FPR = 144, WII_OSCTX_SRR0 = 408, WII_OSCTX_SRR1 = 412, WII_OSCTX_MODE = 416,
    WII_OSCTX_STATE = 418, WII_OSCTX_GQR = 420, WII_OSCTX_STATE_EXC = 0x2
};

#ifdef PPC_CONTEXT_H_INCLUDED
void wii_os_save_context(PPCContext& ctx, uint32_t osctx);
void wii_os_load_context(PPCContext& ctx, uint8_t* base, uint32_t osctx);
/* Registers of the running fiber; nullptr while the boot fiber has never switched (use your own ctx). */
PPCContext* wii_threads_live_ctx();
#endif

#ifdef __cplusplus
extern "C" {
#endif
/* Called for situations the fiber model does not handle; must not return. Default prints + aborts. */
extern void (*wii_threads_fatal_hook)(const char* why, uint32_t osctx);
unsigned wii_threads_fiber_count(void);       /* fibers created, including the boot one */
unsigned long long wii_threads_switches(void);
/* Deepest host stack use of each fiber created after the boot one (wii_memstat_stack_depth), in creation order.
 * Writes up to max values, returns the number of fibers. */
unsigned wii_threads_stack_depths(size_t* out, unsigned max);
#ifdef __cplusplus
}
#endif
#endif
