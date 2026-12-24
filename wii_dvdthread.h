/*
 * wii_dvdthread.h - disc reads (wii_dvd_read) next to the game instead of in the middle of it.
 *
 * On a Wii DVDReadAbsAsyncPrio only queues the read; the drive copies into RAM while the game goes on, and an interrupt runs
 * the callback. So: submit() at the call, the idle loop (WiiIdleHook) takes finished reads and does what the interrupt would
 * do. The game side is one thread (all guest threads are fibers of it); only the read itself runs on the worker.
 *   WII_DVD_SYNC    not used: the hook reads at once, as before (default on the PC)
 *   WII_DVD_LATE    test: the read happens when the idle loop looks for it. Same order for the game as THREAD with turbo.
 *   WII_DVD_THREAD  own thread (default on the 3DS)
 * Order: one read at a time, lowest prio value first, then first come first served (the SDK's waiting queues).
 */
#ifndef WII_DVDTHREAD_H
#define WII_DVDTHREAD_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct WiiDvdJob {
    uint64_t off;                  /* byte offset on the disc */
    uint32_t addr, len;            /* guest RAM */
    uint32_t block, cb;            /* DVDCommandBlock*, callback: for the game side */
    int32_t  prio;
    int      ok;                   /* result: 0 = failed, text in wii_dvdthread_error() */
} WiiDvdJob;
typedef struct WiiDvdThreadStats {
    uint64_t reads, bytes, busy_ticks;                       /* worker: finished reads (wii_dvdthread_clock units) */
    uint64_t opens, open_ticks;                              /* files opened for them, part of busy_ticks (wii_dvd_clock) */
    uint64_t waits, wait_ticks;                              /* game side: wait() calls that had to wait */
    unsigned max_open, cancelled;
} WiiDvdThreadStats;

enum { WII_DVD_SYNC = 0, WII_DVD_LATE, WII_DVD_THREAD };
#define WII_DVD_JOBS 32
int      wii_dvdthread_start(int mode, int core, int prio);  /* 0, or -1: no thread, stays WII_DVD_SYNC */
int      wii_dvdthread_mode(void);
int      wii_dvdthread_submit(const WiiDvdJob* j);           /* 0, or -1: WII_DVD_JOBS reads open already */
unsigned wii_dvdthread_open(void);                           /* submitted and not taken or cancelled yet */
/* Waits until a finished read can be taken, at most ns (UINT64_MAX: no limit). 1 = there is one; 0 = time over / none open. */
int      wii_dvdthread_wait(uint64_t ns);
int      wii_dvdthread_take(WiiDvdJob* out);                 /* 1: the oldest finished read, now closed */
/* DVDCancel: forgets the open read of this block (waits if it is being read right now). 1 = it was open. After it nothing
 * writes to its memory any more. */
int      wii_dvdthread_cancel(uint32_t block, WiiDvdJob* out);
const char* wii_dvdthread_error(void);                       /* of the last failed read taken */
void     wii_dvdthread_stop(void);                           /* ends the thread after the current read; the rest is dropped */
void     wii_dvdthread_stats(WiiDvdThreadStats* out);
extern uint64_t (*wii_dvdthread_clock)(void);

#ifdef __cplusplus
}
#endif
#endif
