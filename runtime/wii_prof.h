/*
 * wii_prof.h - where the host CPU time goes (3DS speed work, 2026-12-12).
 *
 * First Azahar run: the game ran ~4.5 GXDrawDone/s instead of ~125 (PC), CPU idle 2%, 57% of the AI ticks dropped.
 * This splits the time so the next run says what to speed up:
 *   areas (exclusive, nestable): interrupt delivery (VI / AI / other, guest handler code included), DSP resume
 *   callback, AX list processing (wii_ax.c), DVD file reads, idle sleep, fiber switches;
 *   everything outside an area = guest code, also charged to the guest thread (OSContext) running it.
 * Off (every call returns at once) until wii_prof_clock is set. One clock read per enter/leave, so only for
 * events up to a few thousand per second: on the 3DS the clock is an SVC (svcGetSystemTick; Citra-based emulators
 * also add emulated ticks per call), and wrapping every hardware access (~10^5-10^6/s, GX pipe) in it made the
 * profiler itself 40% of an Azahar run (2026-12-12). Hardware accesses are counted instead (wii_launcher.h).
 * Only one guest fiber runs at a time, so one global stack is enough: a fiber switch enters WII_PROF_SWITCH on the
 * old fiber and the fiber that starts running leaves it (wii_threads.cpp).
 */
#ifndef WII_PROF_H
#define WII_PROF_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    WII_PROF_GUEST = 0, WII_PROF_IRQ_VI, WII_PROF_IRQ_AI, WII_PROF_IRQ_OTHER, WII_PROF_DSP_CB, WII_PROF_AX,
    WII_PROF_DVD, WII_PROF_IDLE, WII_PROF_SWITCH, WII_PROF_GX, WII_PROF_N
};
#define WII_PROF_MAX_DEPTH 16
#define WII_PROF_MAX_THREADS 32

extern const char* const wii_prof_names[WII_PROF_N];
extern uint64_t (*wii_prof_clock)(void);      /* NULL: profiler off */
extern uint64_t wii_prof_ticks[WII_PROF_N];   /* exclusive time per area, in clock units */
extern unsigned long long wii_prof_errors;
extern volatile unsigned char wii_prof_area_now; /* innermost area right now (for wii_sampler.h on another core) */    /* leave without enter / stack overflow (should stay 0) */

void wii_prof_enter(unsigned area);
void wii_prof_leave(void);
/* the running guest thread changed: guest-code time from now on is charged to osctx (0 = boot thread, unbound) */
void wii_prof_thread(uint32_t osctx);
/* per-thread guest-code time, in first-seen order; returns the number of threads (may exceed max) */
unsigned wii_prof_threads(uint32_t* osctx, uint64_t* ticks, unsigned max);
uint64_t wii_prof_total(void);                /* sum of all areas up to the last clock read */
void wii_prof_flush(void);                    /* charges the time up to now (call before reading the counters) */
void wii_prof_reset(void);

#ifdef __cplusplus
}
#endif
#endif
