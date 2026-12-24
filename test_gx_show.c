/* test_gx_show.c - gx_show.h: which picture is on the screen at which refresh. A model in steps of 10 us: the game's retrace clock, frames that
 * take the game / GX thread / GPU a varying time (two pictures on their way at most), the screen; the old rule (two buffers, handed over at
 * once, 59.94 Hz) beside the new one. Host: gcc -std=c11 -I 3ds/launcher/source test_gx_show.c -lm */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "gx_show.h"
static unsigned long checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (fails++ < 20) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static unsigned rs = 1;
static double rnd(void) { rs = rs * 1664525u + 1013904223u; return (double)(rs >> 8) / 16777216.0; }
#define LCD 16.7137
typedef struct { double cpu, jit, spike, spike_ms, gpu; } Scene;                /* ms of the game's thread, +- jitter, share of long frames, how much longer, GPU */
typedef struct { unsigned shown, repeat, unseen, tear, order; double wait; double rate; } Res;
static Res run(const Scene* c, int neu, double secs, double phase)
{
    Res r = {0};
    GxShow s; gxs_init(&s);
    double vi = 5, period = 1000 / 59.94, free_at = 0, gpu_free = 0, vbl = phase;      /* the game's thread / the GPU are busy until */
    double done[8]; int buf[8]; unsigned num[8]; unsigned head = 0, tail = 0;           /* pictures on their way */
    unsigned pic = 0, in[GXS_BUFS] = {0}, last = 0;
    int old_front = 0, old_pend = -1, old_next = 1; unsigned old_pic[2] = {0};
    double waits = 0; unsigned nwait = 0, held = 0;
    int pend_lcd = -1;                                                                  /* what the screen will take */
    const double warm = 3000;
    for (double t = 0; t < secs * 1000; t += 0.01) {
        if (t >= vi && t >= free_at && head - tail < 2) {                               /* a frame begins; late: at once (the retrace waits, 4 at most) */
            const double w = c->cpu + c->jit * (rnd() * 2 - 1) + (rnd() < c->spike ? c->spike_ms * rnd() : 0);
            free_at = t + w;
            vi += period; if (t > vi + 4 * period) vi = t + period;
            const double g0 = free_at - c->gpu * 0.5 > gpu_free ? free_at - c->gpu * 0.5 : gpu_free;       /* the GPU starts while the frame is still made */
            gpu_free = g0 + c->gpu * (0.95 + 0.1 * rnd());
            if (gpu_free < free_at + 0.5) gpu_free = free_at + 0.5;
            done[head % 8] = gpu_free; num[head % 8] = ++pic;
            if (neu) { const int b = gxs_take(&s); CHECK(b >= 0, "no buffer"); buf[head % 8] = b; if (b >= 0) { if (b == pend_lcd || b == s.shown) r.tear++; } }
            else { buf[head % 8] = old_next; old_next ^= 1; }
            head++;
        }
        if (head != tail && t >= done[tail % 8]) {                                      /* finished */
            const unsigned k = tail++ % 8;
            if (neu) {
                in[buf[k]] = num[k];
                if (s.n_sent && s.sent[0] != buf[k]) r.order++;
                const int b = gxs_ready(&s, t);
                if (b >= 0) pend_lcd = b;
            } else {
                if (buf[k] == old_front && t > warm) r.tear++;                          /* it was written while on the screen */
                old_pic[buf[k]] = num[k];
                old_pend = buf[k];
            }
        }
        if (t >= vbl) {
            vbl += LCD;
            unsigned p;
            if (neu) {
                if (pend_lcd >= 0) { waits += t - s.ready[pend_lcd]; nwait++; pend_lcd = -1; }
                const int b = gxs_refresh(&s, t, 0);
                if (b >= 0) pend_lcd = b;
                p = s.shown >= 0 ? in[s.shown] : 0;
                period = gxs_period(&s, LCD);
            } else { if (old_pend >= 0) { old_front = old_pend; old_pend = -1; } p = old_pic[old_front]; }
            if (p < last) r.order++;
            if (t > warm) {
                if (p == last) { r.repeat++; held++; } else { r.shown++; if (p > last + 1) r.unseen += p - last - 1; held = 0; }
            }
            last = p;
        }
    }
    r.wait = nwait ? waits / nwait : 0; r.rate = pic / secs;
    return r;
}
int main(void)
{
    static const struct { const char* name; Scene c; double max_repeat; } T[] = {      /* repeats a minute the new rule may have */
        {"calm level (11 +- 1 ms)", {11, 1, 0, 0, 9}, 1},
        {"level (13 +- 2 ms)", {13, 2, 0, 0, 11}, 1},
        {"level, 1 frame in 60 up to 9 ms longer", {12, 1.5, 1 / 60.0, 9, 10}, 12},
        {"level, 1 frame in 300 up to 25 ms longer", {12, 1.5, 1 / 300.0, 25, 10}, 12},
        {"heavy GPU (14.5 ms)", {12, 1.5, 0, 0, 14.5}, 2},
    };
    printf("pictures a minute that stay twice / are never seen / are written while on the screen; wait before the refresh\n");
    for (unsigned i = 0; i < sizeof T / sizeof *T; i++) {
        Res o = {0}, n = {0};
        const int N = 6; const double S = 63;
        for (int k = 0; k < N; k++) {
            rs = 77u + (unsigned)k; const Res a = run(&T[i].c, 0, S, k * 2.7);
            rs = 77u + (unsigned)k; const Res b = run(&T[i].c, 1, S, k * 2.7);
            o.repeat += a.repeat; o.unseen += a.unseen; o.tear += a.tear; o.wait += a.wait / N;
            n.repeat += b.repeat; n.unseen += b.unseen; n.tear += b.tear; n.wait += b.wait / N; n.order += b.order; n.rate += b.rate / N;
        }
        printf("  %-42s before %6.1f /%6.1f /%6.1f   now %5.1f /%5.1f /%4.1f  %4.1f ms, %.2f frames/s\n", T[i].name, o.repeat / (double)N, o.unseen / (double)N, o.tear / (double)N,
               n.repeat / (double)N, n.unseen / (double)N, n.tear / (double)N, n.wait, n.rate);
        CHECK(n.repeat <= T[i].max_repeat * N, "%s: %.1f repeats a minute", T[i].name, n.repeat / (double)N);
        CHECK(n.unseen <= T[i].max_repeat * N, "%s: %.1f pictures a minute never seen", T[i].name, n.unseen / (double)N);
        CHECK(!n.tear, "%s: %u pictures written while on the screen", T[i].name, n.tear);
        CHECK(!n.order, "%s: order", T[i].name);
        CHECK(n.wait < 1.9 * LCD, "%s: wait %.1f ms", T[i].name, n.wait);
        CHECK(n.rate > 59.5 && n.rate < 60.1, "%s: %.2f frames a second", T[i].name, n.rate);
    }
    {   /* too slow for 60: every picture is shown, none waits long */
        const Scene c = {20, 2, 0, 0, 12}; rs = 5; const Res n = run(&c, 1, 60, 1);
        CHECK(!n.unseen && !n.tear && !n.order, "20 ms a frame: %u unseen %u tears", n.unseen, n.tear);
        CHECK(n.wait < 1.1 * LCD, "20 ms a frame: wait %.1f", n.wait);
    }
    {   /* random order of events: never two uses of one buffer, a picture is always found, the counts add up */
        for (unsigned seed = 1; seed < 400; seed++) {
            rs = seed * 7919u; GxShow s; gxs_init(&s);
            unsigned sent = 0, ready = 0; double t = 0; int scr = -1, lcd = -1;
            for (int i = 0; i < 4000; i++) {
                t += rnd() * 9;
                const double x = rnd();
                if (x < 0.36 && sent - ready < 2) { const int b = gxs_take(&s); CHECK(b >= 0 && b != scr && b != lcd, "seed %u: buffer %d taken, on the screen %d, handed over %d", seed, b, scr, lcd); sent++; }
                else if (x < 0.7 && sent != ready) { const int b = gxs_ready(&s, t); ready++; if (b >= 0) { CHECK(lcd < 0, "two in one refresh"); lcd = b; } }
                else { const int late = rnd() < 0.1; if (!late && lcd >= 0) { scr = lcd; lcd = -1; } const int b = gxs_refresh(&s, t, late); if (b >= 0) { CHECK(lcd < 0, "seed %u: handed over twice", seed); lcd = b; } }
                unsigned n[5] = {0}; for (unsigned k = 0; k < GXS_BUFS; k++) n[s.st[k]]++;
                CHECK(n[GXS_SENT] == sent - ready && n[GXS_WAITING] == s.n_wait && n[GXS_HANDED] == (s.handed >= 0) && n[GXS_SHOWN] == (s.shown >= 0), "seed %u: states", seed);
                CHECK(s.n_wait <= 1, "seed %u: %u pictures wait: the picture falls behind the buttons", seed, s.n_wait);
                CHECK(s.shown == scr && s.handed == lcd, "seed %u: %d %d on the screen, %d %d handed over", seed, s.shown, scr, s.handed, lcd);
            }
            const unsigned all = s.stay[0] + s.stay[1] + s.stay[2] + s.stay[3] + s.unseen + s.n_wait + (s.handed >= 0) + (s.shown >= 0);
            CHECK(all == ready, "seed %u: %u pictures finished, %u accounted for", seed, ready, all);
        }
    }
    {   /* four pictures finished within one refresh: the first is handed over, the newest waits, the two between are never shown */
        GxShow s; gxs_init(&s); int b[4];
        for (int i = 0; i < 4; i++) { b[i] = gxs_take(&s); const int h = gxs_ready(&s, i); CHECK(h == (i ? -1 : b[0]), "burst: picture %d", i); }
        CHECK(s.unseen == 2 && s.n_wait == 1 && s.wait[0] == b[3], "burst: %u unseen, %u wait", s.unseen, s.n_wait);
        CHECK(gxs_refresh(&s, 5, 0) == b[3], "burst: the newest is next");
    }
    {   /* the clock: jitter, a missed refresh, a pause */
        for (int k = 0; k < 40; k++) {
            GxsClock c = {0}; const double p = 1e9 / (59.70 + 0.006 * k); double t = 1e9; rs = 3u + (unsigned)k;
            for (int i = 0; i < 5000; i++) { t += p; if (i % 700 == 699) continue; if (i == 2500) t += 3e9; gxs_clock(&c, (uint64_t)(t + 4e5 * rnd())); }
            CHECK(fabs(c.period / p - 1) < 2e-4, "clock %.4f Hz measured as %.4f", 1e9 / p, c.period ? 1e9 / c.period : 0);
        }
        GxsClock c = {0}; for (int i = 0; i < 2000; i++) gxs_clock(&c, 1000000000ull + (uint64_t)i * 20000000ull);
        CHECK(c.period == 0, "50 Hz taken for this screen");
    }
    printf("gx_show: %lu checks, %lu failed\n", checks, fails);
    return fails != 0;
}
