/* wii_memstat.c - see wii_memstat.h */
#define _DEFAULT_SOURCE   /* mincore, madvise under -std=c11 */
#include "wii_memstat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __linux__
#include <sys/mman.h>
#include <unistd.h>
#endif

static int page_used(const uint8_t* p, size_t n)
{
    size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, p + i, 8); if (w) return 1; }
    for (; i < n; i++) if (p[i]) return 1;
    return 0;
}

WiiMemRegionStat wii_memstat_region(const uint8_t* buf, size_t size)
{
    WiiMemRegionStat s = { 0, 0, 0 };
    for (size_t off = 0; off < size; off += WII_MEMSTAT_PAGE) {
        const size_t n = size - off < WII_MEMSTAT_PAGE ? size - off : WII_MEMSTAT_PAGE;
        s.pages++;
        if (page_used(buf + off, n)) { s.used++; s.highest_end = off + n; }
    }
    return s;
}

static size_t field_kb(const char* text, const char* name)
{
    const char* p = text;
    const size_t len = strlen(name);
    while ((p = strstr(p, name)) != NULL) {
        if (p == text || p[-1] == '\n') return (size_t)strtoull(p + len, NULL, 10);
        p += len;
    }
    return 0;
}

void wii_memstat_parse_status(const char* text, size_t* rss_kb, size_t* hwm_kb)
{
    *rss_kb = field_kb(text, "VmRSS:");
    *hwm_kb = field_kb(text, "VmHWM:");
}

void wii_memstat_host(size_t* rss_kb, size_t* hwm_kb)
{
    *rss_kb = *hwm_kb = 0;
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return;
    char buf[8192];
    const size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    wii_memstat_parse_status(buf, rss_kb, hwm_kb);
}

size_t wii_memstat_stack_depth(const void* base, size_t size)
{
#ifdef __linux__
    const size_t ps = (size_t)sysconf(_SC_PAGESIZE);
    const uintptr_t lo = (uintptr_t)base & ~(uintptr_t)(ps - 1), hi = (uintptr_t)base + size;
    const size_t pages = (hi - lo + ps - 1) / ps;
    unsigned char* v = malloc(pages);
    if (!v) return 0;
    size_t depth = 0;
    if (mincore((void*)lo, hi - lo, v) == 0)
        for (size_t i = 0; i < pages; i++)
            if (v[i] & 1) { depth = hi - (lo + i * ps); break; }
    free(v);
    return depth;
#else
    (void)base; (void)size;
    return 0;
#endif
}
