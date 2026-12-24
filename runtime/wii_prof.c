#include "wii_prof.h"
#include <string.h>

const char* const wii_prof_names[WII_PROF_N] = {
    "guest code", "VI interrupt", "AI interrupt", "other interrupts", "DSP callback", "AX lists (C)",
    "DVD file reads", "idle sleep", "fiber switch", "GX backend"
};
uint64_t (*wii_prof_clock)(void);
uint64_t wii_prof_ticks[WII_PROF_N];
unsigned long long wii_prof_errors;
volatile unsigned char wii_prof_area_now;

static unsigned char g_stack[WII_PROF_MAX_DEPTH];
static unsigned g_depth;
static uint64_t g_last;
static int g_started;
static uint32_t g_thr_ctx[WII_PROF_MAX_THREADS];
static uint64_t g_thr_ticks[WII_PROF_MAX_THREADS];
static unsigned g_thr_n = 1;                  /* slot 0 = boot thread / unbound (osctx 0) */
static unsigned g_thr_cur;
static unsigned g_thr_total;                  /* distinct threads seen, including ones beyond the table */

static void charge(void)
{
    const uint64_t now = wii_prof_clock();
    if (!g_started) { g_started = 1; g_last = now; return; }
    const uint64_t d = now - g_last;
    g_last = now;
    const unsigned area = g_depth ? g_stack[g_depth - 1] : WII_PROF_GUEST;
    wii_prof_ticks[area] += d;
    if (area == WII_PROF_GUEST) g_thr_ticks[g_thr_cur] += d;
}

void wii_prof_enter(unsigned area)
{
    if (!wii_prof_clock) return;
    charge();
    if (g_depth == WII_PROF_MAX_DEPTH || area >= WII_PROF_N) { wii_prof_errors++; return; }
    g_stack[g_depth++] = (unsigned char)area;
    wii_prof_area_now = (unsigned char)area;
}

void wii_prof_leave(void)
{
    if (!wii_prof_clock) return;
    charge();
    if (!g_depth) { wii_prof_errors++; return; }
    g_depth--;
    wii_prof_area_now = g_depth ? g_stack[g_depth - 1] : WII_PROF_GUEST;
}

void wii_prof_thread(uint32_t osctx)
{
    if (!wii_prof_clock) return;
    charge();
    unsigned i;
    for (i = 0; i < g_thr_n; i++) if (g_thr_ctx[i] == osctx) { g_thr_cur = i; return; }
    g_thr_total++;
    if (g_thr_n == WII_PROF_MAX_THREADS) { g_thr_cur = 0; wii_prof_errors++; return; }
    g_thr_ctx[g_thr_n] = osctx;
    g_thr_ticks[g_thr_n] = 0;
    g_thr_cur = g_thr_n++;
}

unsigned wii_prof_threads(uint32_t* osctx, uint64_t* ticks, unsigned max)
{
    unsigned i;
    for (i = 0; i < g_thr_n && i < max; i++) { osctx[i] = g_thr_ctx[i]; ticks[i] = g_thr_ticks[i]; }
    return g_thr_n;
}

uint64_t wii_prof_total(void)
{
    uint64_t t = 0;
    for (unsigned i = 0; i < WII_PROF_N; i++) t += wii_prof_ticks[i];
    return t;
}

void wii_prof_flush(void) { if (wii_prof_clock) charge(); }

void wii_prof_reset(void)
{
    memset(wii_prof_ticks, 0, sizeof wii_prof_ticks);
    memset(g_thr_ctx, 0, sizeof g_thr_ctx);
    memset(g_thr_ticks, 0, sizeof g_thr_ticks);
    g_depth = 0; g_started = 0; wii_prof_area_now = WII_PROF_GUEST; g_thr_n = 1; g_thr_cur = 0; g_thr_total = 0;
    wii_prof_errors = 0;
}
