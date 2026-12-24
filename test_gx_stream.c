/* test_gx_stream.c - gx_stream.h: when the GPU gets a part of the frame and whether a frame is drawn at all, in a model of the
 * launcher's three workers: the game's thread (one frame a retrace, waits in GXDrawDone after 17 % of its work until the GX
 * thread is through with the last frame, its stream comes between 35 % and 100 %), the GX thread and the GPU. Checked: the
 * game keeps its full speed whatever the GPU needs as long as its own threads can, and the pictures stay as many as the GPU can
 * draw. With CIA 38's rule the same model slows the game down as the console did (hardware run 8: 84 % on the world map).
 * What it does NOT check: the console. The times are run 8's, the GPU's for CIA 39 are predictions.
 * gcc -std=c11 -O2 -Wall -Wextra -I 3ds/launcher/source test_gx_stream.c -o t && ./t */
#include "gx_stream.h"
#include <stdio.h>
static int fails; static unsigned long checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static unsigned rs = 1; static double rnd(void) { rs = rs * 1103515245u + 12345u; return (double)(rs >> 16 & 0x7FFF) / 16383.5 - 1.0; }
#define P 16.683
typedef struct Res { double speed, fps, longest; unsigned forced; } Res;      /* % of real time, pictures a second, longest time without a new one */
/* game: ms of the game's thread a frame, gx / skip: of the GX thread for a drawn / a left out frame, gpu: of the GPU; old: CIA 38's rule */
static Res run(double game, double gx, double skip, double gpu, int stream, int old, double jitter)
{
    double due = P, t = 0, gx_free = 0, gpu_free = 0, gx_end = 0, held = 0, last = 0, longest = 0; unsigned row = 0, drawn = 0, forced = 0;
    enum { N = 6000 };
    for (int i = 0; i < N; i++) {
        const double start = t > due ? t : due;                  /* the retrace: when it is due and the game is ready for it */
        due += P;
        if (start > due + 4 * P) due = start + P;                /* wii_irq.h WII_PACER_MAX_LAG */
        const double c = game * (1 + jitter * rnd()), g = gpu * (1 + jitter * rnd()), dd = start + 0.17 * c, go = dd > gx_end ? dd : gx_end;
        held = go - dd;
        const double s0 = go + 0.18 * c, s1 = go + 0.83 * c;     /* its stream */
        double b = s0 > gx_free ? s0 : gx_free, done;
        const int busy = gpu_free > b;
        const double left = busy ? gpu_free - b : 0;
        const double w = old ? (busy ? left > 25 ? -1 : 25 : 0) : gx_frame_wait(b - due, busy, busy ? left : -1, held, row, 25);
        if (w < 0) { row++; forced += !busy; done = b + skip; }
        else {
            if (busy) b = gpu_free;
            row = 0; drawn++;
            done = b + gx; if (done < s1) done = s1;
            gpu_free = stream ? b + 0.6 + g > done + 0.8 ? b + 0.6 + g : done + 0.8 : done + 0.4 + g;
            if (i > 20 && gpu_free - last > longest) longest = gpu_free - last;
            last = gpu_free;
        }
        if (done < s1) done = s1;
        gx_free = gx_end = done;
        t = go + 0.83 * c;
    }
    const double total = t > due - P ? t : due - P;
    return (Res){N * P / total * 100, drawn / total * 1000, longest, forced};
}
int main(void)
{
    /* the lists */
    CHECK(!gx_split_due(GX_SPLIT_FIRST - 1, 0, 1, 0) && gx_split_due(GX_SPLIT_FIRST, 0, 1, 0), "first list");
    CHECK(!gx_split_due(GX_SPLIT_IDLE - 1, 1, 1, 0) && gx_split_due(GX_SPLIT_IDLE, 1, 1, 0) && !gx_split_due(GX_SPLIT_IDLE, 1, 0, 0) && gx_split_due(GX_SPLIT_BUSY, 1, 0, 0), "the next");
    CHECK(!gx_split_due(100000, GX_SPLIT_MAX, 1, 0) && !gx_split_due(100000, GX_SPLIT_MAX, 1, 1) && gx_split_due(2, 3, 0, 1), "at most / the test");
    CHECK(GX_SPLIT_MAX + 8 < 32, "citro3d's queue: 32 entries; picture, clears, transfers and the last list come on top");
    /* the rule */
    CHECK(gx_frame_wait(-10, 0, -1, 0, 0, 25) == 0 && gx_frame_wait(50, 0, -1, 0, 0, 25) == 0, "a free GPU is used");
    CHECK(gx_frame_wait(50, 0, -1, 5, 0, 25) < 0 && gx_frame_wait(50, 0, -1, 5, 1, 25) == 0, "far behind because of the GX thread: every other frame");
    CHECK(gx_frame_wait(-10, 1, 5, 0, 0, 25) >= 5 && gx_frame_wait(-10, 1, 30, 0, 0, 25) < 0 && gx_frame_wait(-10, 1, -1, 0, 0, 25) > 0, "a busy one waited for while there is time");
    CHECK(gx_frame_wait(GX_LATE_WAIT, 1, 0.1, 0, 0, 25) < 0 && gx_frame_wait(-10, 1, 0.1, 0, 0, 0) < 0, "no time: left out");
    /* the model against hardware run 8, world map: 12.2 ms game, 7.9 ms GX thread, 46 ms GPU: 84 % measured, 3 game frames a picture */
    const Res h = run(12.2, 7.9, 3, 46, 0, 1, 0.1);
    CHECK(h.speed > 78 && h.speed < 97 && h.fps > 15 && h.fps < 21, "CIA 38 on the map: %.0f %% speed, %.1f pictures/s", h.speed, h.fps);
    unsigned n = 0; double worst = 100;
    for (double game = 9; game <= 14.6; game += 1.4) for (double gx = 5; gx <= 11; gx += 1.5) for (double gpu = 6; gpu <= 50; gpu += 2) for (int st = 0; st < 2; st++) {
        if (game * 0.83 + gx * 0.35 > 15.2) continue;            /* its own threads could not */
        const Res a = run(game, gx, gx * 0.4, gpu, st, 0, 0.1), o = run(game, gx, gx * 0.4, gpu, st, 1, 0.1);
        n++; if (a.speed < worst) worst = a.speed;
        CHECK(a.speed > 99.0, "game %.1f GX %.1f GPU %.0f stream %d: %.1f %% speed", game, gx, gpu, st, a.speed);
        CHECK(a.fps > 0.88 * o.fps, "game %.1f GX %.1f GPU %.0f stream %d: %.1f pictures/s, CIA 38's rule %.1f", game, gx, gpu, st, a.fps, o.fps);
        CHECK(a.longest < 2 * (gpu + gx + 4) + P, "game %.1f GX %.1f GPU %.0f stream %d: %.0f ms without a picture", game, gx, gpu, st, a.longest);
        if (st && gpu <= 14 && gx <= 11) CHECK(a.fps > 58.5, "streamed, game %.1f GX %.1f GPU %.0f: %.1f pictures/s", game, gx, gpu, a.fps);
    }
    CHECK(n > 300, "only %u cases", n);
    /* the game's own thread too slow: leaving pictures out would not help, all are drawn */
    const Res s = run(21, 6, 3, 10, 1, 0, 0.05);
    CHECK(s.speed < 90 && s.fps > 0.95 * s.speed * 0.5994, "slow game thread: %.0f %% speed, %.1f pictures/s", s.speed, s.fps);
    /* the GX thread too slow: pictures are left out, the game gets faster than with CIA 38's rule */
    const Res x = run(10, 19, 5, 10, 1, 0, 0.05), y = run(10, 19, 5, 10, 1, 1, 0.05);
    CHECK(x.speed > y.speed + 5 && x.fps > 25, "slow GX thread: %.0f %% speed, %.1f pictures/s; CIA 38's rule %.0f %%", x.speed, x.fps, y.speed);
    const Res m0 = run(12.2, 8.5, 3, 13, 0, 0, 0.1), m1 = run(12.2, 8.5, 3, 13, 1, 0, 0.1);
    printf("gx_stream.h: %lu checks, %d failed; model, slowest game %.1f %%; world map with a predicted 13 ms of GPU: %.1f pictures/s whole frames, %.1f in parts; CIA 38 there: %.0f %% speed, %.1f pictures/s\n",
           checks, fails, worst, m0.fps, m1.fps, h.speed, h.fps);
    return fails != 0;
}
