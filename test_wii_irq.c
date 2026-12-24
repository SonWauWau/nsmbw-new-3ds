#define _POSIX_C_SOURCE 200809L
/* VI/AI pacer arithmetic and the idle loop's choice of interrupt (pure, no clock except the sleep check). */
#include "wii_irq.h"
#include <stdio.h>
#include <time.h>
static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
int main(void)
{
    WiiPacer p = { 1000, 0, 0, 0 };
    CHECK(wii_pacer_wait(&p, 5000) == 1000 && p.next_ns == 6000);        /* first event one period away */
    CHECK(wii_pacer_wait(&p, 5600) == 400);
    CHECK(wii_pacer_wait(&p, 6000) == 0);
    wii_pacer_fire(&p, 6000);
    CHECK(p.next_ns == 7000 && p.fired == 1 && p.dropped == 0);
    wii_pacer_fire(&p, 9500);                                            /* late but within MAX_LAG: catch up */
    CHECK(p.next_ns == 8000 && p.dropped == 0 && wii_pacer_wait(&p, 9500) == 0);
    wii_pacer_fire(&p, 20000);                                           /* far behind: resync */
    CHECK(p.next_ns == 21000 && p.dropped == 11 && p.fired == 3);
    {   /* idle scheduling (wii_irq_next): VI only until AIStartDMA */
        WiiPacer* f; uint64_t w;
        wii_irq_vi.next_ns = 0;
        CHECK(wii_irq_next(100, &w, &f) == WII_IRQ_PI_VI && f == &wii_irq_vi && w == WII_VI_PERIOD_NS);
        wii_irq_raise(19); wii_irq_raise(19);
        CHECK(wii_irq_next(100, &w, &f) == 19 && w == 0 && f == 0);         /* one-shot while the retrace is not due */
        CHECK(wii_irq_next(100, &w, &f) == WII_IRQ_PI_VI && f == &wii_irq_vi); /* raised twice, delivered once */
        wii_irq_raise(19); wii_irq_raise(3);
        const uint64_t due = wii_irq_vi.next_ns;
        CHECK(wii_irq_next(due, &w, &f) == 3 && w == 0 && f == 0);          /* raised one-shots before a due retrace, */
        CHECK(wii_irq_next(due, &w, &f) == 19 && w == 0 && f == 0);         /* lowest number first */
        CHECK(wii_irq_next(due, &w, &f) == WII_IRQ_PI_VI && w == 0);        /* then the due retrace */
        wii_pacer_fire(&wii_irq_vi, due);
        CHECK(wii_irq_next(due, &w, &f) == WII_IRQ_PI_VI && w == WII_VI_PERIOD_NS);

        /* AI DMA started at t: ticks every 3 ms, interleaved with the retrace by due time */
        const uint64_t t = due + 1000;
        wii_irq_ai_start();
        CHECK(wii_irq_ai.period_ns == WII_AI_PERIOD_NS);
        CHECK(wii_irq_next(t, &w, &f) == WII_IRQ_DSP_AI && f == &wii_irq_ai && w == WII_AI_PERIOD_NS);
        unsigned ai = 0, vi = 0;
        uint64_t now = t;
        while (now < t + 100000000ull) {                                      /* 100 ms of idle */
            const int irq = wii_irq_next(now, &w, &f);
            now += w;
            wii_pacer_fire(f, now);
            if (irq == WII_IRQ_DSP_AI) ai++; else if (irq == WII_IRQ_PI_VI) vi++;
        }
        CHECK(ai >= 33 && ai <= 34 && vi >= 5 && vi <= 7);                    /* 100/3 and 100/16.68 */
        CHECK(wii_irq_ai.dropped == 0 && wii_irq_vi.dropped == 0);
        wii_irq_ai_start();                                                   /* AIStartDMA again: no restart */
        CHECK(wii_irq_ai.next_ns != 0);
        /* both due and a one-shot raised: the one-shot, then the retrace, then the AI tick */
        wii_irq_vi.next_ns = wii_irq_ai.next_ns = now;
        wii_irq_raise(19);
        CHECK(wii_irq_next(now, &w, &f) == 19 && w == 0 && f == 0);
        CHECK(wii_irq_next(now, &w, &f) == WII_IRQ_PI_VI); wii_pacer_fire(f, now);
        CHECK(wii_irq_next(now, &w, &f) == WII_IRQ_DSP_AI && w == 0); wii_pacer_fire(f, now);
        /* overload (3DS run 5): every AI handler takes longer than the 3 ms tick, so the AI tick is due again at
           every idle, even right after a MAX_LAG resync. A one-shot raised meanwhile (PE finish from GXDrawDone)
           must still come next (the old order starved it forever: draws/s 0.0), and the pacer drops ticks. */
        {
            unsigned oneshots = 0, ticks = 0;
            for (int k = 0; k < 1000; k++) {
                if (k == 500) wii_irq_raise(WII_IRQ_PI_PE_FINISH);
                const int irq = wii_irq_next(now, &w, &f);
                if (irq == WII_IRQ_PI_PE_FINISH) { oneshots++; CHECK(k == 500 && f == 0); continue; }
                ticks++;
                now += w;                                                     /* WiiIdleHook: sleep if not due, */
                wii_pacer_fire(f, now);                                       /* fire, */
                now += 5000000ull;                                            /* then the 5 ms handler */
            }
            CHECK(oneshots == 1 && ticks == 999 && wii_irq_ai.dropped > 0);   /* delivered at once; AI drops ticks */
        }
        /* CPU-bound game (3DS run 6): the idle loop is reached every 40 ms, so the retrace (16.7 ms) and the AI tick
           (3 ms) are both due at every visit. Both must keep coming; longest-due first, ties to the retrace. */
        {
            unsigned vi = 0, ai = 0;
            for (int k = 0; k < 1000; k++) {
                const int irq = wii_irq_next(now, &w, &f);
                now += w;
                wii_pacer_fire(f, now);
                if (irq == WII_IRQ_PI_VI) vi++; else if (irq == WII_IRQ_DSP_AI) ai++;
                now += 40000000ull;                                           /* guest frame between idle visits */
            }
            CHECK(vi > 300 && ai > 300);
        }
        wii_irq_vi.next_ns = now - 1000; wii_irq_ai.next_ns = now - 2000;
        CHECK(wii_irq_next(now, &w, &f) == WII_IRQ_DSP_AI && w == 0);        /* AI due longer: first */
        wii_irq_vi.next_ns = now - 3000;
        CHECK(wii_irq_next(now, &w, &f) == WII_IRQ_PI_VI && w == 0);         /* retrace due longer: first */
        wii_irq_vi.next_ns = wii_irq_ai.next_ns = now - 500;
        CHECK(wii_irq_next(now, &w, &f) == WII_IRQ_PI_VI);                    /* tie: the retrace */
        /* and a due AI tick still comes right after the one-shots */
        wii_irq_vi.next_ns = now + WII_VI_PERIOD_NS; wii_irq_ai.next_ns = now; wii_irq_raise(19);
        CHECK(wii_irq_next(now, &w, &f) == 19);
        CHECK(wii_irq_next(now, &w, &f) == WII_IRQ_DSP_AI && w == 0);
    }
    {   /* the retrace held back while GXDrawDone waits for the GX thread: never fired, never lost, AI ticks and one-shots go on */
        uint64_t now = wii_irq_now_ns(), w; WiiPacer* f;
        wii_irq_vi.next_ns = now - 5000; wii_irq_ai.next_ns = now - 1000;
        const unsigned long long fired = wii_irq_vi.fired;
        wii_irq_vi_hold = 1;
        CHECK(wii_irq_next(now, &w, &f) == WII_IRQ_DSP_AI && w == 0); wii_pacer_fire(f, now);
        CHECK(wii_irq_next(now, &w, &f) == WII_IRQ_PI_VI && w == 1000000u);   /* look again, nothing to deliver */
        wii_irq_raise(19);
        CHECK(wii_irq_next(now, &w, &f) == 19);
        CHECK(wii_irq_next(now + 2990000u, &w, &f) == WII_IRQ_DSP_AI && w > 0 && w < 1000000u);
        wii_irq_vi_hold = 0;
        CHECK(wii_irq_next(now, &w, &f) == WII_IRQ_PI_VI && w == 0 && wii_irq_vi.fired == fired);
        wii_irq_vi.next_ns = now + 8000000u; wii_irq_ai.next_ns = now + 20000000u;
        wii_irq_vi_hold = 1;
        CHECK(wii_irq_next(now, &w, &f) == WII_IRQ_PI_VI && w == 8000000u);   /* not due yet: as without */
        wii_irq_vi_hold = 0;
    }
    {   /* idle accounting: every requested sleep is added, and the sleep really waits */
        const uint64_t before = wii_irq_slept_ns, t0 = wii_irq_now_ns();
        wii_irq_sleep_ns(2000000u); wii_irq_sleep_ns(1000000u);
        CHECK(wii_irq_slept_ns - before == 3000000u);
        CHECK(wii_irq_now_ns() - t0 >= 3000000u);
    }
    {   /* turbo (--turbo): no real sleep, the clock jumps by the requested time */
        struct timespec r0, r1;
        clock_gettime(CLOCK_MONOTONIC, &r0);
        const uint64_t t0 = wii_irq_now_ns(), before = wii_irq_slept_ns;
        wii_irq_turbo = 1;
        wii_irq_sleep_ns(500000000u);
        const uint64_t t1 = wii_irq_now_ns();
        wii_irq_turbo = 0;
        clock_gettime(CLOCK_MONOTONIC, &r1);
        const double real = (r1.tv_sec - r0.tv_sec) + (r1.tv_nsec - r0.tv_nsec) / 1e9;
        CHECK(t1 - t0 >= 500000000u && real < 0.25);
        CHECK(wii_irq_slept_ns - before == 500000000u);
        const uint64_t t2 = wii_irq_now_ns();
        CHECK(t2 >= t1);                              /* stays monotonic after turbo ends */
    }
    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
