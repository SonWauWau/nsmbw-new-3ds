/* wii_memstat.h - RAM measurement for the 3DS budget (CLAUDE.md: biggest risk, measure early).
 * Guest side: 4 KB pages that hold any non-zero byte at the moment of the call. This is NOT "allocated":
 * zero-filled memory the game owns counts as unused, and freed memory that still holds data counts as used.
 * It is what a lazily committed guest RAM would need right now, if zero pages stayed uncommitted.
 * Host side: VmRSS / VmHWM from /proc/self/status (Linux only; 0 elsewhere). */
#ifndef WII_MEMSTAT_H
#define WII_MEMSTAT_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define WII_MEMSTAT_PAGE 4096u
typedef struct WiiMemRegionStat {
    size_t pages;           /* pages in the region (a partial last page counts) */
    size_t used;            /* pages with a non-zero byte */
    size_t highest_end;     /* offset just past the last used page, 0 if none */
} WiiMemRegionStat;
WiiMemRegionStat wii_memstat_region(const uint8_t* buf, size_t size);
/* kB values of "VmRSS:" and "VmHWM:" from a /proc/self/status text; missing fields give 0. */
void wii_memstat_parse_status(const char* text, size_t* rss_kb, size_t* hwm_kb);
void wii_memstat_host(size_t* rss_kb, size_t* hwm_kb);   /* reads /proc/self/status */
/* Deepest use of a downward-growing stack mapped at [base, base+size): bytes from the lowest page the kernel has
 * committed (mincore) to the top. Exact per 4 KB page only if the mapping has no huge pages (MADV_NOHUGEPAGE).
 * Linux only; 0 elsewhere or on error. */
size_t wii_memstat_stack_depth(const void* base, size_t size);
#ifdef __cplusplus
}
#endif
#endif
