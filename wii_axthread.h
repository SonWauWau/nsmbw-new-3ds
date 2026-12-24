/*
 * wii_axthread.h - the sound chip's work (wii_ax_process_list) on its own thread (New 3DS core 1 or 2; host: a pthread).
 *
 * Same order as the hardware: the AX library sends the frame's command list early in the AI interrupt and goes on with
 * the AUX effects and the sound library's callback while the DSP mixes; it touches the DSP's results only in the next AI
 * interrupt, after the DSP said "done". So: submit() at DSPSendMailToDSP, wait() before the next AI interrupt is
 * delivered (WiiIdleHook) and before anything outside the game looks at guest RAM (dump, lockstep, stop).
 * Evidence that nothing else depends on the moment: test_ax_thread.sh runs the game with every list mixed at once
 * (submit), as late as allowed (--ax-late: inside wait) and on the thread: same guest RAM, same sound, byte for byte.
 */
#ifndef WII_AXTHREAD_H
#define WII_AXTHREAD_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct WiiAxThreadStats {
    uint64_t lists;
    uint64_t waits;            /* wait() calls that really had to wait */
    uint64_t wait_ticks;       /* ... and for how long (wii_axthread_clock units) */
    uint64_t busy_ticks;       /* time the thread spent mixing */
} WiiAxThreadStats;

enum { WII_AX_SYNC = 0, WII_AX_LATE, WII_AX_THREAD };
/* mode WII_AX_THREAD: starts the thread. core: 3DS processor id, prio: 3DS priority; ignored on the host.
 * Returns 0, or -1 (thread not created: stays WII_AX_SYNC). */
int  wii_axthread_start(int mode, int core, int prio);
int  wii_axthread_mode(void);
/* 0, or -1 = a list failed (this one in WII_AX_SYNC, else an earlier one): text in wii_axthread_error() */
int  wii_axthread_submit(uint32_t addr, uint32_t size);
int  wii_axthread_wait(void);
const char* wii_axthread_error(void);
void wii_axthread_stop(void);                      /* waits, ends the thread; later lists run in submit() */
const WiiAxThreadStats* wii_axthread_stats(void);  /* after wait(): exact */
extern uint64_t (*wii_axthread_clock)(void);

#ifdef __cplusplus
}
#endif
#endif
