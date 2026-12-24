/* test_wii_memstat.c - page counting + /proc status parsing */
#define _DEFAULT_SOURCE   /* mincore, madvise under -std=c11 */
#include "wii_memstat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
int main(void)
{
    const size_t P = WII_MEMSTAT_PAGE, N = 10 * P + 100;          /* partial last page */
    uint8_t* b = calloc(1, N);
    WiiMemRegionStat s = wii_memstat_region(b, N);
    CHECK(s.pages == 11 && s.used == 0 && s.highest_end == 0);
    b[P + 4095] = 1;                                              /* last byte of page 1 */
    b[3 * P + 7] = 0x80;                                          /* unaligned byte in page 3 */
    s = wii_memstat_region(b, N);
    CHECK(s.used == 2 && s.highest_end == 4 * P);
    b[N - 1] = 5;                                                 /* last byte of the partial page */
    s = wii_memstat_region(b, N);
    CHECK(s.used == 3 && s.highest_end == N);
    b[N - 1] = 0; b[3 * P + 7] = 0;
    s = wii_memstat_region(b, N);
    CHECK(s.used == 1 && s.highest_end == 2 * P);
    s = wii_memstat_region(b + 1, 3);                             /* tiny unaligned region */
    CHECK(s.pages == 1 && s.used == 0);
    free(b);
    size_t rss, hwm;
    wii_memstat_parse_status("Name:\tx\nVmPeak:\t 999 kB\nVmHWM:\t   2048 kB\nVmRSS:\t    1024 kB\n", &rss, &hwm);
    CHECK(rss == 1024 && hwm == 2048);
    wii_memstat_parse_status("XVmRSS: 5 kB\nVmHWM: 7 kB\n", &rss, &hwm);   /* name must start a line */
    CHECK(rss == 0 && hwm == 7);
    wii_memstat_host(&rss, &hwm);
    CHECK(rss > 0 && hwm >= rss);                                 /* Linux / WSL */
    {   /* stack depth: 64-page NORESERVE mapping without huge pages, touched like a downward stack */
        const size_t S = 64 * P;
        uint8_t* st = mmap(NULL, S, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        CHECK(st != MAP_FAILED);
        madvise(st, S, MADV_NOHUGEPAGE);
        CHECK(wii_memstat_stack_depth(st, S) == 0);
        st[S - 1] = 1;                                            /* top page */
        CHECK(wii_memstat_stack_depth(st, S) == P);
        st[60 * P] = 1;                                           /* first byte of page 60 */
        CHECK(wii_memstat_stack_depth(st, S) == 4 * P);
        st[10 * P + 4095] = 1;                                    /* last byte of page 10: deepest */
        CHECK(wii_memstat_stack_depth(st, S) == 54 * P);
        CHECK(wii_memstat_stack_depth(st + 20 * P, 44 * P) == 4 * P);    /* sub-range above page 10: deepest is page 60 */
        munmap(st, S);
    }
    printf("wii_memstat: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
