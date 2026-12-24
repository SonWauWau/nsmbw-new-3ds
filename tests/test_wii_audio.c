/* Tests the sound ring (wii_audio.c) and the demand clock together with the interrupt order (wii_irq.c): data order and
 * wrap-around, start / gap / fade behaviour, and a simulated game that is busy for F ms per frame on one CPU while a
 * sound device reads in real time. Simulated time, no threads, no sound device. */
#include "wii_audio.h"
#include "wii_irq.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
#define MS 1000000ull

typedef struct { double tempo, vi_per_s; unsigned gaps; unsigned long long silence, ai; unsigned max_fill, reserve; } Sim;
/* One CPU. The "game": a retrace makes it busy for frame_ms, an AI interrupt costs ai_us. The device pulls 384 samples every
 * 12 ms. load: one stretch of load_ms in the middle. dead: the device never reads. */
static Sim sim(double frame_ms, double ai_us, double secs, double load_ms, int dead, int demand)
{
    static int16_t blk[2 * 96], out[2 * 384];
    for (int i = 0; i < 192; i++) blk[i] = 1000;
    wii_audio_reset();
    memset(&wii_irq_vi, 0, sizeof wii_irq_vi); wii_irq_vi.period_ns = WII_VI_PERIOD_NS;
    memset(&wii_irq_ai, 0, sizeof wii_irq_ai); wii_irq_ai_start();
    wii_irq_ai_want = demand ? wii_audio_want : 0;
    uint64_t now = 1000 * MS, pull = now; const uint64_t t0 = now, end = now + (uint64_t)(secs * 1e9);
    int loaded = 0;
    Sim r = { 0 };
    while (now < end) {
        uint64_t wait; WiiPacer* fire;
        const int irq = wii_irq_next(now, &wait, &fire);
        uint64_t till = now + wait;
        wii_pacer_fire(fire, till);
        if (irq == WII_IRQ_DSP_AI) { till += (uint64_t)(ai_us * 1e3); r.ai++; }
        else {
            till += (uint64_t)(frame_ms * 1e6);
            if (load_ms && !loaded && now > t0 + (end - t0) / 2) { till += (uint64_t)(load_ms * 1e6); loaded = 1; }
        }
        for (; !dead && pull <= till; pull += 12 * MS) wii_audio_pull(out, 384);       /* device time passes meanwhile */
        now = till;
        if (irq == WII_IRQ_DSP_AI) wii_audio_push(blk, 96);
    }
    const double s = (double)(now - t0) / 1e9;
    r.tempo = (double)wii_audio_stats.pulled / 32000 / s; r.vi_per_s = (double)wii_irq_vi.fired / s;
    r.gaps = wii_audio_stats.gaps; r.silence = wii_audio_stats.silence; r.max_fill = wii_audio_stats.fill_max; r.reserve = wii_audio_reserve;
    return r;
}

int main(void)
{
    /* 1. order and wrap: odd sizes through three ring lengths, starts only at the prebuffer */
    static int16_t in[2 * 96], out[2 * 1024];
    wii_audio_reset();
    unsigned w = 0, r = 0, bad = 0, n = 0;
    while (wii_audio_fill() + 96 <= 1900) { for (int i = 0; i < 96; i++) { in[2 * i] = (int16_t)(w & 0x3FFF); in[2 * i + 1] = (int16_t)-(int)(w & 0x3FFF); w++; } wii_audio_push(in, 96); }
    CHECK(wii_audio_pull(out, 100) == 0 && out[0] == 0 && out[199] == 0 && wii_audio_stats.gaps == 0 && wii_audio_stats.silence == 0);
    while (r < 3 * WII_AUDIO_RING) {
        while (wii_audio_fill() < 4000) { for (int i = 0; i < 96; i++) { in[2 * i] = (int16_t)(w & 0x3FFF); in[2 * i + 1] = (int16_t)-(int)(w & 0x3FFF); w++; } wii_audio_push(in, 96); }
        n = 1 + (r * 7) % 1000;
        if (wii_audio_pull(out, n) != n) bad++;
        for (unsigned i = 0; i < n; i++, r++)
            if (r >= 64) bad += out[2 * i] != (int16_t)(r & 0x3FFF) || out[2 * i + 1] != (int16_t)-(int)(r & 0x3FFF);
            else bad += abs(out[2 * i]) > (int)r;                           /* fade in */
    }
    CHECK(bad == 0 && wii_audio_stats.gaps == 0 && wii_audio_stats.dropped == 0);

    /* 2. running dry: the rest fades to silence, one gap counted, nothing plays again before the prebuffer is there */
    wii_audio_reset();
    for (int i = 0; i < 192; i++) in[i] = 6400;
    for (int k = 0; k < 22; k++) wii_audio_push(in, 96);                    /* 2112 samples */
    CHECK(wii_audio_pull(out, 1024) == 1024 && out[0] == 0 && out[2 * 32] == 3200 && out[2 * 64] == 6400);
    CHECK(wii_audio_pull(out, 1024) == 1024);
    CHECK(wii_audio_pull(out, 200) == 64 && out[2 * 63] == 6400 && out[2 * 64] == 6300 && out[2 * 96] < 3300 && out[2 * 128] == 0 && out[399] == 0);
    CHECK(wii_audio_stats.gaps == 1 && wii_audio_stats.silence == 136);
    wii_audio_push(in, 96);
    CHECK(wii_audio_pull(out, 50) == 0 && out[0] == 0 && wii_audio_stats.gaps == 1 && wii_audio_fill() == 96);
    /* a full ring drops the whole new block and keeps the old data */
    wii_audio_reset();
    for (unsigned k = 0; k < WII_AUDIO_RING / 96 + 3; k++) { in[0] = (int16_t)k; wii_audio_push(in, 96); }
    CHECK(wii_audio_stats.dropped == 3 * 96 && wii_audio_fill() == WII_AUDIO_RING / 96 * 96);

    /* 3. the game at several speeds: tempo right, no gaps after the start, reserve only as big as needed */
    static const double F[6] = { 8, 16, 33, 52, 77, 110 };
    for (int i = 0; i < 6; i++) {
        const Sim s = sim(F[i], 300, 30, 0, 0, 1);
        if (s.tempo < 0.99 || s.gaps > 1) printf("  frame %.0f ms: tempo %.3f, %u gaps, %.1f vi/s, reserve %.0f ms, fill max %.0f ms\n", F[i], s.tempo, s.gaps, s.vi_per_s, s.reserve / 32.0, s.max_fill / 32.0);
        CHECK(s.tempo > 0.99 && s.tempo < 1.01);
        CHECK(s.gaps <= 1);
        CHECK(s.max_fill < 32 * (F[i] * 2.6 + 110));
        CHECK(s.vi_per_s > (F[i] < 12 ? 55 : 1000 / (F[i] / 0.9 + 1) * 0.9));
    }
    const Sim old = sim(52, 300, 30, 0, 0, 0);                              /* the 3 ms clock: what CIA 32 did */
    CHECK(old.tempo < 0.4);

    /* 4. a loading stretch of 1.5 s: one pause, then right again, and the reserve does not grow from it */
    const Sim ld = sim(52, 300, 30, 1500, 0, 1);
    CHECK(ld.gaps >= 1 && ld.gaps <= 2 && ld.tempo > 0.93 && ld.reserve < 32 * 120);
    /* 5. nobody reads: the game still gets its AI ticks (~333 per s) and its retraces, the ring just drops */
    const Sim dd = sim(8, 100, 10, 0, 1, 1);
    CHECK(dd.ai > 1500 && dd.vi_per_s > 50 && wii_audio_stats.dropped > 0);
    /* 6. sound dearer than real time (4 ms of CPU per 3 ms block): broken sound, but the game still gets frames */
    const Sim ex = sim(20, 4000, 20, 0, 0, 1);
    if (!(ex.vi_per_s > 2 && ex.gaps > 1)) printf("  too dear: %.1f vi/s, %u gaps, tempo %.2f\n", ex.vi_per_s, ex.gaps, ex.tempo);
    CHECK(ex.vi_per_s > 2 && ex.gaps > 1);
    printf("wii_audio: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
