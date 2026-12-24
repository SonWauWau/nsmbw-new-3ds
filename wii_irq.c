#define _POSIX_C_SOURCE 200809L
#include "wii_irq.h"
#include <time.h>

void (*wii_irq_fatal_hook)(const char* why);
WiiPacer wii_irq_vi = { WII_VI_PERIOD_NS, 0, 0, 0 };
WiiPacer wii_irq_ai = { 0, 0, 0, 0 };

void wii_irq_ai_start(void)
{
    if (!wii_irq_ai.period_ns) { wii_irq_ai.period_ns = WII_AI_PERIOD_NS; wii_irq_ai.next_ns = 0; }
}

uint64_t wii_pacer_wait(WiiPacer* p, uint64_t now)
{
    if (!p->next_ns) p->next_ns = now + p->period_ns;
    return now >= p->next_ns ? 0 : p->next_ns - now;
}

void wii_pacer_fire(WiiPacer* p, uint64_t now)
{
    p->fired++;
    p->next_ns += p->period_ns;
    if (now > p->next_ns + WII_PACER_MAX_LAG * p->period_ns) {
        p->dropped += (now - p->next_ns) / p->period_ns;
        p->next_ns = now + p->period_ns;
    }
}

static uint32_t pending;
int wii_irq_vi_hold;
int (*wii_irq_ai_want)(uint64_t now_ns, uint64_t* later_ns);
static unsigned ai_run;                              /* AI interrupts in a row while a retrace was due */

static int next_on_demand(uint64_t now, uint64_t vi_wait, uint64_t* wait_ns, WiiPacer** fire)
{
    uint64_t later = 0;
    const int want = wii_irq_ai_want(now, &later), vi_due = !vi_wait;
    if (!vi_due) ai_run = 0;
    if ((want == 2 && ai_run < WII_AI_BURST) || (want && !vi_due)) {
        ai_run += vi_due;
        wii_irq_ai.next_ns = now;                    /* no clock: never "behind", nothing counted as dropped */
        *fire = &wii_irq_ai;
        return WII_IRQ_DSP_AI;
    }
    if (!vi_due && !want && later < vi_wait) {
        *wait_ns = later; wii_irq_ai.next_ns = now + later; *fire = &wii_irq_ai;
        return WII_IRQ_DSP_AI;
    }
    ai_run = 0;
    *wait_ns = vi_wait; *fire = &wii_irq_vi;
    return WII_IRQ_PI_VI;
}

void wii_irq_raise(unsigned irq) { pending |= 1u << (irq & 31); }

int wii_irq_next(uint64_t now, uint64_t* wait_ns, WiiPacer** fire)
{
    uint64_t vi_wait = wii_pacer_wait(&wii_irq_vi, now);
    if (wii_irq_vi_hold && vi_wait < 1000000u) vi_wait = 1000000u;
    const int ai_on = wii_irq_ai.period_ns != 0;
    const uint64_t ai_wait = ai_on ? wii_pacer_wait(&wii_irq_ai, now) : 0;
    *wait_ns = 0;
    if (pending)
        for (int i = 0; i < 32; i++)
            if (pending & (1u << i)) { pending &= ~(1u << i); *fire = 0; return i; }
    if (ai_on && wii_irq_ai_want) return next_on_demand(now, vi_wait, wait_ns, fire);
    const int vi_due = !vi_wait, ai_due = ai_on && !ai_wait;
    if (ai_due && (!vi_due || wii_irq_ai.next_ns < wii_irq_vi.next_ns)) { *fire = &wii_irq_ai; return WII_IRQ_DSP_AI; }
    if (vi_due) { *fire = &wii_irq_vi; return WII_IRQ_PI_VI; }
    if (ai_on && ai_wait < vi_wait) { *wait_ns = ai_wait; *fire = &wii_irq_ai; return WII_IRQ_DSP_AI; }
    *wait_ns = vi_wait; *fire = &wii_irq_vi;
    return WII_IRQ_PI_VI;
}

uint64_t wii_irq_virtual_ns;
uint64_t wii_irq_now_ns(void)
{
    if (wii_irq_virtual_ns) return (wii_irq_virtual_ns += 500) + wii_irq_skew_ns;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec + wii_irq_skew_ns;
}

int wii_irq_turbo;
uint64_t wii_irq_skew_ns;

uint64_t wii_irq_slept_ns;

void wii_irq_sleep_ns(uint64_t ns)
{
    wii_irq_slept_ns += ns;
    if (wii_irq_turbo) { wii_irq_skew_ns += ns; return; }   /* no sleep: the clock jumps instead */
    struct timespec ts = { (time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull) };
    while (nanosleep(&ts, &ts) != 0) {}
}
