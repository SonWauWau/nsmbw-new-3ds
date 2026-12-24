/*
 * wii_irq.h - interrupt delivery policy (no hardware model).
 *
 * The guest never gets asynchronous interrupts. Instead the runtime calls the handler the game
 * registered in __OSInterruptHandlers[] (0x80003040) at points where it is safe:
 *   - the scheduler's idle loop (SelectThread, nothing runnable): wait in real time for the next event.
 * Generated so far: the VI retrace (interrupt 24, 59.94 Hz), the AI DMA interrupt (5, one per AX frame
 * once AIStartDMA ran) and one-shot requests raised by hooks (PE finish, 19: the "GP" has consumed
 * everything the moment it is sent). Known gap: a thread that never
 * idles (busy low-priority thread) gets neither; delivery at OSRestoreInterrupts is the next step.
 */
#ifndef WII_IRQ_H
#define WII_IRQ_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { WII_IRQ_DSP_AI = 5, WII_IRQ_PI_PE_FINISH = 19, WII_IRQ_PI_VI = 24 };
#define WII_IRQ_HANDLERS 0x80003040u
#define WII_VI_PERIOD_NS 16683350ull       /* 1 / 59.94 Hz (NTSC field rate) */
/* One AI DMA block per AX frame: __AXOutInit (801A1DD0) queues 384-byte blocks = 96 stereo 16-bit samples,
 * at 32 kHz = 3 ms. The 32 kHz rate is from memory of the AX docs (AI can also run at 48 kHz), not read from
 * the game's AI setup. */
#define WII_AI_PERIOD_NS 3000000ull
#define WII_PACER_MAX_LAG 4                /* behind by more periods: resync, count them as dropped */

typedef struct WiiPacer {
    uint64_t period_ns, next_ns;           /* next_ns 0 = not started */
    unsigned long long fired, dropped;
} WiiPacer;

/* ns to wait before the next event is due (0 = due now). Starts the pacer one period after now. */
uint64_t wii_pacer_wait(WiiPacer* p, uint64_t now_ns);
/* Consume the due event: next += period; if more than MAX_LAG periods behind, next = now + period. */
void     wii_pacer_fire(WiiPacer* p, uint64_t now_ns);

/* One-shot interrupts (0..31). Raising twice before delivery is one interrupt, like a hardware cause bit. */
void wii_irq_raise(unsigned irq);
/* AI DMA running (AIStartDMA HLE): AI interrupts every WII_AI_PERIOD_NS from now on. */
void wii_irq_ai_start(void);
/* What the idle loop delivers next, at time now: returns the interrupt; *wait_ns = how long to sleep first;
 * *fire = the pacer to fire after the sleep (NULL for a one-shot, which is taken and cleared).
 * Order: the lowest raised one-shot, then the due periodic event that has been due longest (tie: the retrace),
 * else the earliest periodic event (sleep until it). Longest-due first, because a CPU-bound game reaches the idle
 * loop only now and then and finds the retrace due every time: with "retrace before AI" the AI tick never came
 * (3DS run 6, 2026-12-12: AI 0.0% from retrace 1200, the sound thread stopped). One-shots first: they are
 * coalesced cause bits raised only while guest code runs, so they cannot flood the pacers; the other way round they could starve (3DS, 2026-12-12: the AI chain was always due, the
 * PE-finish one-shot never came, GXDrawDone waited forever). A pacer that falls behind drops ticks (MAX_LAG). */
int  wii_irq_next(uint64_t now_ns, uint64_t* wait_ns, WiiPacer** fire);
/* Real-time sound output: if set, AI interrupts follow the sound device's demand instead of the 3 ms clock (wii_audio.h:
 * wii_audio_want; 2 = needed now, 1 = room, 0 = full, *later_ns = ask again). Order then: one-shots, AI if 2, the retrace
 * if due, AI if 1. At most WII_AI_BURST AI interrupts in a row while a retrace is due: sound that is too expensive
 * for the CPU must not stop the game. */
extern int (*wii_irq_ai_want)(uint64_t now_ns, uint64_t* later_ns);
/* 1: the retrace is held back (nsmbw_hle.cpp: a GXDrawDone waits for the GX thread). The game waits for a retrace right after
 * GXDrawDone; one that came during the wait would be gone and cost it a whole one more: 30 frames/s instead of ~47 on the map
 * (Azahar at 100%, 2026-12-22). wii_irq_next then answers WII_IRQ_PI_VI only with *wait_ns >= 1 ms: nothing to deliver, look again. */
extern int wii_irq_vi_hold;
#define WII_AI_BURST 64                              /* 192 ms of sound */

uint64_t wii_irq_now_ns(void);                       /* CLOCK_MONOTONIC */
void     wii_irq_sleep_ns(uint64_t ns);
/* total ns requested from wii_irq_sleep_ns (only the idle loop sleeps: idle time while waiting for a retrace) */
extern uint64_t wii_irq_slept_ns;
/* Turbo (host profiling, --turbo): wii_irq_sleep_ns does not sleep but moves wii_irq_now_ns forward by the same
 * amount (wii_irq_skew_ns), so the game runs as fast as the CPU allows and sees the same retrace / AI rhythm in its
 * own time. Off (0) by default and on the 3DS. Guest timebase must then come from wii_irq_now_ns too (launcher). */
extern int wii_irq_turbo;
extern uint64_t wii_irq_skew_ns;
/* Not 0 (launcher --lockstep): no real clock at all, every look at the clock is 0.5 us later. Two builds of the same game
 * code then see the same times in the same order, so their RAM can be compared frame by frame. With turbo. */
extern uint64_t wii_irq_virtual_ns;
extern void (*wii_irq_fatal_hook)(const char* why);  /* idle with nothing that could ever wake a thread */
extern WiiPacer wii_irq_vi;
extern WiiPacer wii_irq_ai;                          /* period_ns 0 until AIStartDMA */

#ifdef __cplusplus
}
#endif
#endif
