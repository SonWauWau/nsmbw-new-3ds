/* cpu_count.h - what the game's CPU core spends its cycles on in the scene on the screen (2026-12-23). Host-tested (test_cpu_count.c); used by main.c.
 * How much of a picture is waiting for code or data that is not in the 16 KB caches is only a model on the PC (tools/line_model.py). The core
 * counts it itself: two events at a time (ARM11 performance monitor, svcControlPerformanceCounter). A finger on the lower screen for 0.8 s
 * starts it (then comes the GPU's turn, gx_probe.h): each pair of events for some retraces, some rounds, about two seconds. Only the time
 * the game computes counts: the counters are read when it goes to sleep and when it wakes up. Off, it costs one test each time.
 * All calls from the game's thread, except cc_want. */
#ifndef CPU_COUNT_H
#define CPU_COUNT_H
#include <stdint.h>
#include <stdio.h>
typedef struct CpuCountIo {                       /* what main.c does with svcControlPerformanceCounter; the test plays a processor */
    int (*open)(void);                            /* 0: there */
    void (*close)(void);
    void (*events)(unsigned a, unsigned b);
    void (*read)(uint32_t v[3]);                  /* event a, event b, cycles; they only count up, modulo 2^32 */
} CpuCountIo;
/* ARM1136/MPCore event numbers (libctru: PerfCounterEvent) */
#define CC_PAIRS 8u
static const struct { uint8_t a, b; const char *an, *bn; } cc_pair[CC_PAIRS] = {
    {8, 0, "instructions", "code lines fetched"}, {1, 2, "cycles waiting for code", "cycles waiting for a result"},
    {10, 11, "data reads", "read misses"}, {12, 13, "data writes", "write misses"},
    {5, 7, "branches", "mispredicted"}, {18, 14, "cycles waiting for the load/store unit", "lines written back"},
    {3, 4, "code pages looked up", "data pages looked up"}, {16, 17, "page table walks", "requests to the L2 cache"}};
#define CC_RETRACES 8u                            /* a pair's turn */
#define CC_ROUNDS 3u
typedef struct CpuCount {
    volatile int want;
    int on, awake;
    unsigned turn, retraces;
    uint32_t last[3];
    uint64_t sum[CC_PAIRS][3];
    unsigned n[CC_PAIRS];
} CpuCount;

static inline void cc_add(CpuCount* c, const CpuCountIo* io)
{
    uint32_t v[3];
    io->read(v);
    if (c->awake) for (int k = 0; k < 3; k++) c->sum[c->turn % CC_PAIRS][k] += (uint32_t)(v[k] - c->last[k]);
    for (int k = 0; k < 3; k++) c->last[k] = v[k];
}
static inline void cc_sleep(CpuCount* c, const CpuCountIo* io) { if (c->on) { cc_add(c, io); c->awake = 0; } }
static inline void cc_wake(CpuCount* c, const CpuCountIo* io) { if (c->on) { cc_add(c, io); c->awake = 1; } }
/* once a retrace, awake. 0: nothing, 1: finished, the sums are there, -1: this machine does not count */
static inline int cc_retrace(CpuCount* c, const CpuCountIo* io)
{
    if (!c->on) {
        if (!c->want) return 0;
        c->want = 0;
        if (io->open()) return -1;
        uint32_t a[3], b[3];
        io->events(cc_pair[0].a, cc_pair[0].b);
        io->read(a); io->read(b);
        if (a[2] == b[2]) { io->close(); return -1; }                   /* Azahar: the calls do nothing */
        for (unsigned p = 0; p < CC_PAIRS; p++) { c->n[p] = 0; for (int k = 0; k < 3; k++) c->sum[p][k] = 0; }
        for (int k = 0; k < 3; k++) c->last[k] = b[k];
        c->turn = c->retraces = 0; c->awake = c->on = 1;
        return 0;
    }
    cc_add(c, io);
    c->n[c->turn % CC_PAIRS]++;
    if (++c->retraces < CC_RETRACES) return 0;
    c->retraces = 0;
    if (++c->turn == CC_PAIRS * CC_ROUNDS) { c->on = 0; io->close(); return 1; }
    io->events(cc_pair[c->turn % CC_PAIRS].a, cc_pair[c->turn % CC_PAIRS].b);
    uint32_t v[3]; io->read(v);
    for (int k = 0; k < 3; k++) c->last[k] = v[k];
    return 0;
}
static inline void cc_print(const CpuCount* c, FILE* f)
{
    uint64_t cyc = 0; unsigned n = 0;
    for (unsigned p = 0; p < CC_PAIRS; p++) { cyc += c->sum[p][2]; n += c->n[p]; }
    fprintf(f, "3DS: the game's CPU core, a retrace: %.0f K cycles awake", n ? (double)cyc / n / 1000.0 : 0.0);
    for (unsigned p = 0; p < CC_PAIRS; p++) {
        const double m = c->n[p] ? 1.0 / c->n[p] / 1000.0 : 0.0;
        fprintf(f, "; %s %.1f K, %s %.1f K (in %.0f K cycles)", cc_pair[p].an, (double)c->sum[p][0] * m, cc_pair[p].bn, (double)c->sum[p][1] * m, (double)c->sum[p][2] * m);
    }
    fprintf(f, "\n");
}
#endif
