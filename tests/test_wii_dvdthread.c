/* test_wii_dvdthread.c - wii_dvdthread (host pthread; run also under -fsanitize=thread) with a stand-in for the disc: every
 * read runs exactly once, lands in the right place before it can be taken, comes back once; prio order; wait() with a time
 * limit; cancel in every state (nothing is written after it returned); errors with their own text; stop with open reads. */
#define _POSIX_C_SOURCE 200809L
#include "wii_dvdthread.h"
#include "wii_dvd.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { if (fails++ < 20) printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static uint32_t ram[4096];                               /* plain variables: ThreadSanitizer proves the hand-over */
static uint64_t order[8192]; static unsigned nread;      /* worker side; looked at only while nothing is open */
static char err[256];
static unsigned slow_us;                                 /* set only while nothing is open */
static uint32_t val(uint64_t off, uint32_t i) { return (uint32_t)(off * 2654435761u) + i * 7; }
static void nap(unsigned us) { struct timespec t = { 0, (long)us * 1000 }; nanosleep(&t, NULL); }
int wii_dvd_read(uint64_t off, uint32_t addr, uint32_t len)
{
    if (slow_us) nap(slow_us); else if (off % 50 == 0) nap(100);
    order[nread++ % 8192] = off;
    if (off >= 1000000) { snprintf(err, sizeof err, "offset %llu is bad", (unsigned long long)off); return 0; }
    for (uint32_t i = 0; i < len; i++) ram[addr + i] = val(off, i);
    return 1;
}
const char* wii_dvd_error(void) { return err; }
unsigned long long wii_dvd_opens(void) { return nread * 2ull; }
unsigned long long wii_dvd_open_ticks(void) { return nread * 3ull; }
static uint64_t clk(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static uint32_t rs = 1;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static int put(uint64_t off, uint32_t slot, int prio) { const WiiDvdJob j = { off, slot * 64, 64, 0x1000 + slot, 0xCB, prio, 0 }; return wii_dvdthread_submit(&j); }
static int right(const WiiDvdJob* j) { for (uint32_t i = 0; i < 64; i++) if (ram[j->addr + i] != val(j->off, i)) return 0; return j->ok && j->len == 64 && j->cb == 0xCB && j->block == 0x1000 + j->addr / 64; }

static void run(int mode)
{
    WiiDvdJob j; WiiDvdThreadStats s;
    nread = 0; slow_us = 0;
    CHECK(wii_dvdthread_start(mode, 2, 0x29) == 0 && wii_dvdthread_mode() == mode && wii_dvdthread_start(mode, 2, 0x29) == -1);
    CHECK(!wii_dvdthread_wait(UINT64_MAX) && !wii_dvdthread_take(&j) && !wii_dvdthread_cancel(0x1000, NULL));   /* nothing open */
    /* random traffic */
    uint8_t used[64] = {0}; uint64_t want[64] = {0}; unsigned open = 0, sent = 0, got = 0, cancelled = 0, bad = 0;
    for (int step = 0; step < 20000; step++) {
        const unsigned r = rnd() % 8, slot = rnd() % 64;
        if (r < 4) {
            if (used[slot]) continue;
            const uint64_t off = 1 + rnd() % 900000;
            const int ok = put(off, slot, (int)(rnd() % 3)) == 0;
            if (ok != (open < WII_DVD_JOBS)) bad++;
            if (ok) { used[slot] = 1; want[slot] = off; open++; sent++; }
        } else if (r < 7) {
            const int w = wii_dvdthread_wait(r == 4 ? 0 : r == 5 ? 20000 : UINT64_MAX), t = wii_dvdthread_take(&j);
            if (w && !t) bad++;                          /* the other way round is fine: it finished in between */
            if (r == 6 && open && !t) bad++;
            if (t) { const unsigned k = j.addr / 64; if (!right(&j) || !used[k] || want[k] != j.off) bad++; used[k] = 0; open--; got++; }
        } else if (rnd() % 4 == 0) {
            const int c = wii_dvdthread_cancel(0x1000 + slot, &j);
            if (c != used[slot] || (c && j.off != want[slot])) bad++;
            if (c) { used[slot] = 0; open--; cancelled++; for (int i = 0; i < 64; i++) ram[slot * 64 + i] = 5; }   /* the game's again */
        }
        if (wii_dvdthread_open() != open) bad++;
    }
    while (wii_dvdthread_wait(UINT64_MAX)) { if (!wii_dvdthread_take(&j) || !right(&j)) bad++; open--; got++; }
    wii_dvdthread_stats(&s);
    CHECK(bad == 0); CHECK(open == 0 && sent == got + cancelled && sent > 5000 && cancelled > 100 && nread <= sent && nread >= got);
    CHECK(s.reads == nread && s.opens == 2ull * nread && s.open_ticks == 3ull * nread && s.bytes == 64ull * nread && s.max_open > 8 && s.max_open <= WII_DVD_JOBS && s.cancelled == cancelled);
    /* prio, then first come first served (the first one may already be running) */
    slow_us = 3000; nread = 0;
    put(10, 1, 2); if (mode == WII_DVD_THREAD) nap(1500);
    put(11, 2, 2); put(12, 3, 1); put(13, 4, 2); put(14, 5, 0); put(15, 6, 1);
    int n = 0; while (wii_dvdthread_wait(UINT64_MAX) && wii_dvdthread_take(&j)) n++;
    static const uint64_t thr[6] = {10, 14, 12, 15, 11, 13}, late[6] = {14, 12, 15, 10, 11, 13};
    CHECK(n == 6 && !memcmp(order, mode == WII_DVD_THREAD ? thr : late, sizeof thr));
    /* the time limit; cancel while it is being read: nothing may arrive afterwards */
    if (mode == WII_DVD_THREAD) {
        slow_us = 30000; put(20, 1, 2);
        const uint64_t t0 = clk(); CHECK(wii_dvdthread_wait(5000000) == 0); const uint64_t t1 = clk();
        CHECK(t1 - t0 >= 4900000 && t1 - t0 < 29000000);
        CHECK(wii_dvdthread_cancel(0x1001, &j) == 1 && j.off == 20 && wii_dvdthread_open() == 0);
        ram[64] = 77; nap(1000); CHECK(ram[64] == 77 && !wii_dvdthread_take(&j));
        slow_us = 2000; put(21, 1, 2); CHECK(wii_dvdthread_wait(500000000) == 1 && wii_dvdthread_take(&j) && right(&j));   /* early */
    }
    /* errors: the text belongs to the read, not to the last one the worker did */
    slow_us = 0; put(1000007, 1, 0); put(5, 2, 1); put(1000009, 3, 2);
    CHECK(wii_dvdthread_wait(UINT64_MAX)); if (mode == WII_DVD_THREAD) nap(3000);
    CHECK(wii_dvdthread_take(&j) && !j.ok && !strcmp(wii_dvdthread_error(), "offset 1000007 is bad"));
    CHECK(wii_dvdthread_wait(UINT64_MAX) && wii_dvdthread_take(&j) && right(&j));
    CHECK(wii_dvdthread_wait(UINT64_MAX) && wii_dvdthread_take(&j) && !j.ok && !strcmp(wii_dvdthread_error(), "offset 1000009 is bad"));
    /* stop with open reads */
    slow_us = 2000; for (unsigned i = 0; i < 10; i++) put(30 + i, i, 1);
    wii_dvdthread_stop();
    CHECK(wii_dvdthread_mode() == WII_DVD_SYNC && wii_dvdthread_open() == 0 && !wii_dvdthread_take(&j));
    wii_dvdthread_stop();                                /* twice is fine */
}
int main(void)
{
    wii_dvdthread_clock = clk;
    run(WII_DVD_LATE); run(WII_DVD_THREAD); run(WII_DVD_LATE); run(WII_DVD_THREAD);
    printf("wii_dvdthread: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
