/* test_wii_drawskip.c - wii_drawskip.h with the pacer of wii_irq.c: a game whose drawing and logic take a given time. gcc wii_irq.c test_wii_drawskip.c */
#include "wii_drawskip.h"
#include "wii_irq.h"
#include <stdio.h>
static int checks, failed;
#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while (0)
typedef struct { double speed, fps; unsigned twice; WiiDrawSkip s; } Run;
/* n retraces of a game that draws for d ms and thinks for l ms, after the start */
static Run play(double d, double l, int skip, unsigned n)
{
    const uint64_t P = 16683350;
    Run r = {0};
    WiiPacer v = {P, 0, 0, 0};
    uint64_t now = 1000000000ull; const uint64_t t0 = now;
    int was = 0;
    for (uint32_t i = 0; i < n; i++) {
        now += wii_pacer_wait(&v, now);
        wii_pacer_fire(&v, now);
        const int left = skip && wii_drawskip(&r.s, i, 7, (int64_t)(now - (v.next_ns - v.period_ns)), v.period_ns, skip == 2);
        if (left && was) r.twice++;
        was = left;
        if (!left) { now += (uint64_t)(d * 1e6); r.fps++; }
        now += (uint64_t)(l * 1e6);
    }
    const double s = (double)(now - t0) / 1e9;
    r.speed = (double)n * (double)P / 1e9 / s; r.fps /= s;
    return r;
}
int main(void)
{
    Run a = play(5, 9, 1, 6000);
    CHECK(a.s.n_skipped == 0 && a.speed > 0.99 && a.fps > 59, "in time: %llu left out, speed %.2f", a.s.n_skipped, a.speed);
    a = play(9, 9, 1, 6000);                             /* 18 ms: 8 % too much */
    Run b = play(9, 9, 0, 6000);
    CHECK(b.speed < 0.94 && a.speed > 0.985 && a.fps > 48 && !a.twice, "a little late: speed %.2f -> %.2f, %.1f -> %.1f pictures/s", b.speed, a.speed, b.fps, a.fps);
    a = play(11, 13, 1, 6000); b = play(11, 13, 0, 6000);     /* the fish: 24 ms */
    CHECK(b.speed < 0.71 && a.speed > 0.88 && !a.twice && a.fps > 26, "far too late: speed %.2f -> %.2f, %.1f -> %.1f pictures/s", b.speed, a.speed, b.fps, a.fps);
    a = play(5, 9, 2, 3000);
    CHECK(a.s.n_skipped > 1400 && !a.twice, "every other: %llu", a.s.n_skipped);
    /* one hiccup of 60 ms: at most two or three pictures are missing, then on as before */
    WiiDrawSkip s = {0}; unsigned left = 0;
    for (uint32_t i = 0; i < 100; i++) left += (unsigned)wii_drawskip(&s, i, 1, i == 50 ? 60000000 : i == 51 ? 45000000 : i == 52 ? 20000000 : 0, 16683350, 0);
    CHECK(left == 2, "%u", left);
    /* a new scene and a gap: the first pictures are drawn however late */
    left = 0; for (uint32_t i = 0; i < WII_DRAWSKIP_STEADY; i++) left += (unsigned)wii_drawskip(&s, 100 + i, 2, 90000000, 16683350, 0);
    CHECK(!left && wii_drawskip(&s, 100 + WII_DRAWSKIP_STEADY, 2, 90000000, 16683350, 0), "new scene: %u", left);
    left = 0; for (uint32_t i = 0; i < WII_DRAWSKIP_STEADY; i++) left += (unsigned)wii_drawskip(&s, 5000 + i, 2, 90000000, 16683350, 0);
    CHECK(!left && wii_drawskip(&s, 5000 + WII_DRAWSKIP_STEADY, 2, 90000000, 16683350, 0), "after a gap: %u", left);
    printf("pictures left out when the game is late: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
