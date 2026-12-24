/*
 * wii_fiber.h - host fibers for guest threads (wii_threads.cpp), one API, two backends.
 *
 *   WII_FIBER_UCONTEXT (default on Linux): swapcontext on mmap'd lazily committed stacks.
 *   WII_FIBER_THREADS  (the 3DS until 2026-12-22, -DWII_FIBER_THREADS): every fiber is a real
 *       host thread; exactly one runs at a time. A switch releases the target's semaphore and
 *       waits on its own. 3DS: libctru threadCreate + LightSemaphore (same priority and core as the
 *       creating thread). Host: pthreads + POSIX semaphores, so the logic is tested here.
 *       No assembly; costs one kernel round trip per switch (NSMBW: ~800 switches/s).
 *   WII_FIBER_ASM (default on __3DS__ since 2026-12-22; ARM and x86-64): all fibers on ONE host thread, a switch saves the
 *       callee-saved registers and the FP control word on the old stack and loads them from the new one: ~60 instructions
 *       instead of a kernel round trip (Azahar, 268 MHz: ~7000 cycles, 3.1 % of the game's core at ~20 switches/retrace).
 *
 * Rules: wii_fiber_self() first, from the thread that will be the boot fiber. A created fiber starts
 * running entry(arg) at the first switch to it; entry must never return. Only the running fiber
 * may call wii_fiber_switch, with itself as `from`.
 */
#ifndef WII_FIBER_H
#define WII_FIBER_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

#if !defined(WII_FIBER_UCONTEXT) && !defined(WII_FIBER_THREADS) && !defined(WII_FIBER_ASM)
#  if defined(__3DS__)
#    define WII_FIBER_ASM 1
#  else
#    define WII_FIBER_UCONTEXT 1
#  endif
#endif

typedef struct WiiFiber WiiFiber;

/* The calling thread as a fiber (the boot fiber). Same object on every call. */
WiiFiber* wii_fiber_self(void);
/* New fiber with a stack of stack_bytes; NULL if it cannot be created. */
WiiFiber* wii_fiber_create(void (*entry)(void*), void* arg, size_t stack_bytes);
/* Suspends `from` (the running fiber) and runs `to`; returns when something switches back to `from`. */
void wii_fiber_switch(WiiFiber* from, WiiFiber* to);
/* Deepest stack use of a created fiber so far, in bytes (ucontext: committed pages; threads: painted
 * stack, 4-byte granularity, blind to the top ~512 bytes and the bottom 4 KB). 0 for the boot fiber. */
size_t wii_fiber_stack_depth(const WiiFiber* f);
const char* wii_fiber_backend(void);

#ifdef __cplusplus
}
#endif
#endif
