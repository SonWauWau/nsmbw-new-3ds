/* wii_prof: exclusive time with nesting, per-thread guest time, fiber-switch pairing, off when no clock. */
#include "wii_prof.h"
#include <stdio.h>
#include <string.h>

static int ok, bad;
#define CHECK(c, m) do { if (c) ok++; else { bad++; printf("FAIL %s (line %d)\n", m, __LINE__); } } while (0)
static uint64_t t;
static uint64_t clk(void) { return t; }

int main(void)
{
    /* off: nothing counted, no errors */
    wii_prof_enter(WII_PROF_AX); t = 100; wii_prof_leave();
    CHECK(wii_prof_total() == 0 && wii_prof_errors == 0, "no clock = off");

    wii_prof_clock = clk; wii_prof_reset();
    t = 1000; wii_prof_thread(0x80001000);           /* first read starts the clock, nothing charged */
    t = 1010; wii_prof_enter(WII_PROF_IRQ_AI);        /* 10 guest (thread A) */
    t = 1030; wii_prof_enter(WII_PROF_AX);            /* 20 AI */
    t = 1080; wii_prof_leave();                        /* 50 AX */
    t = 1085; wii_prof_leave();                        /* 5 AI */
    t = 1100; wii_prof_thread(0x80002000);            /* 15 guest (thread A) */
    t = 1140; wii_prof_enter(WII_PROF_IDLE);          /* 40 guest (thread B) */
    t = 1200; wii_prof_leave();                        /* 60 idle */
    wii_prof_flush();
    CHECK(wii_prof_ticks[WII_PROF_AX] == 50, "nested area counts only its own time");
    CHECK(wii_prof_ticks[WII_PROF_IRQ_AI] == 25, "outer area excludes the nested one");
    CHECK(wii_prof_ticks[WII_PROF_GUEST] == 65 && wii_prof_ticks[WII_PROF_IDLE] == 60, "guest and idle time");
    CHECK(wii_prof_total() == 200, "areas add up to the wall time since the first read");
    uint32_t ctx[8]; uint64_t tk[8];
    unsigned n = wii_prof_threads(ctx, tk, 8);
    CHECK(n == 3 && ctx[0] == 0 && tk[0] == 0, "slot 0 = boot thread (unused here)");
    CHECK(ctx[1] == 0x80001000 && tk[1] == 25 && ctx[2] == 0x80002000 && tk[2] == 40, "guest time per thread");

    /* fiber switch: entered on the old fiber, left by the one that starts; the new fiber's time is its own */
    t = 1300; wii_prof_enter(WII_PROF_SWITCH);        /* 100 guest (thread B) */
    t = 1307; wii_prof_leave(); wii_prof_thread(0x80001000);   /* 7 switch */
    t = 1320; wii_prof_flush();                        /* 13 guest (thread A) */
    n = wii_prof_threads(ctx, tk, 8);
    CHECK(wii_prof_ticks[WII_PROF_SWITCH] == 7 && tk[1] == 38 && tk[2] == 140, "switch pairing and re-found thread");
    CHECK(wii_prof_errors == 0, "balanced use: no errors");

    /* misuse is counted, never crashes */
    wii_prof_leave();
    CHECK(wii_prof_errors == 1, "leave without enter counted");
    for (int i = 0; i < WII_PROF_MAX_DEPTH + 2; i++) wii_prof_enter(WII_PROF_DVD);
    CHECK(wii_prof_errors == 3, "stack overflow counted");
    wii_prof_reset();
    for (unsigned i = 0; i < WII_PROF_MAX_THREADS + 3; i++) { t += 1; wii_prof_thread(0x80100000 + i); }
    CHECK(wii_prof_threads(ctx, tk, 0) == WII_PROF_MAX_THREADS && wii_prof_errors == 4, "thread table full: counted, slot 0 used");
    CHECK(strcmp(wii_prof_names[WII_PROF_AX], "AX lists (C)") == 0 && wii_prof_names[WII_PROF_N - 1], "names");
    printf("wii_prof: %d passed, %d failed\n", ok, bad);
    return bad != 0;
}
