/* test_wii_axthread.c - wii_axthread (host pthread; run also under -fsanitize=thread) with a stand-in for the mixer: every
 * list runs exactly once and in order, never before submit and never after wait returned, in all three modes; a failing
 * list is reported exactly once with its text; stop finishes the open list. */
#include "wii_axthread.h"
#include "wii_ax.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static uint32_t ran, last_addr, last_size, fail_at;      /* plain variables: ThreadSanitizer proves the hand-over */
static uint32_t ram[256];
int wii_ax_process_list(uint32_t addr, uint32_t size, char* err, size_t n)
{
    if (addr % 100 == 0) { struct timespec ts = { 0, 200000 }; nanosleep(&ts, NULL); }
    ran++; last_addr = addr; last_size = size;
    for (int i = 0; i < 256; i++) ram[i] = ram[i] * 3 + addr;
    if (addr == fail_at) { snprintf(err, n, "list %u is bad", addr); return -1; }
    return 0;
}
static uint64_t clk(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

static void run(int mode, uint32_t want[256])
{
    ran = 0; fail_at = 0; memset(ram, 0, sizeof ram);
    CHECK(wii_axthread_start(mode, 2, 0x28) == 0 && wii_axthread_mode() == mode);
    CHECK(wii_axthread_wait() == 0);                      /* nothing open */
    unsigned bad = 0;
    for (uint32_t i = 1; i <= 3000; i++) {
        if (wii_axthread_submit(i, i * 2)) bad++;
        if (mode == WII_AX_SYNC ? ran != i : mode == WII_AX_LATE ? ran != i - 1 : 0) bad++;
        if (i % 3) {                                      /* else: the next submit waits */
            if (wii_axthread_wait() || ran != i || last_addr != i || last_size != i * 2) bad++;
            ram[i % 256] += i;                            /* the game touches the results after wait */
        }
    }
    CHECK(bad == 0);
    CHECK(wii_axthread_wait() == 0 && ran == 3000);
    if (want[0]) CHECK(!memcmp(want, ram, sizeof ram)); else memcpy(want, ram, sizeof ram);
    CHECK(wii_axthread_stats()->lists == 3000);
    /* errors */
    fail_at = 7;
    const int s = wii_axthread_submit(7, 0), w = wii_axthread_wait();
    CHECK(mode == WII_AX_SYNC ? s == -1 && w == 0 : s == 0 && w == -1);
    CHECK(!strcmp(wii_axthread_error(), "list 7 is bad"));
    CHECK(wii_axthread_wait() == 0);                      /* reported once */
    if (mode != WII_AX_SYNC) {
        CHECK(wii_axthread_submit(7, 0) == 0 && wii_axthread_submit(8, 0) == -1);   /* by the next submit */
        ran = 0;
    }
    fail_at = 0; ran = 0;
    CHECK(wii_axthread_submit(900, 0) == 0);              /* a slow one: still running when stop comes */
    wii_axthread_stop();
    CHECK(ran == 1 && last_addr == 900 && wii_axthread_mode() == WII_AX_SYNC);
    CHECK(wii_axthread_submit(10, 0) == 0 && ran == 2);   /* after stop: at once */
    wii_axthread_stop();                                  /* twice is fine */
}

int main(void)
{
    static uint32_t want[256];
    wii_axthread_clock = clk;
    run(WII_AX_SYNC, want); run(WII_AX_LATE, want); run(WII_AX_THREAD, want); run(WII_AX_THREAD, want);
    printf("wii_axthread: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
