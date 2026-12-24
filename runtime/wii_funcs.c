#include "wii_funcs.h"
#include <stdio.h>
#include <stdlib.h>

typedef struct { uint32_t guest; void* host; size_t order; } Entry;
static Entry* g_tab;
static size_t g_n;

/* direct-mapped, in front of the binary search: 8192 x 8 bytes on the 3DS */
#define CACHE_BITS 13
typedef struct { uint32_t guest; void* host; } Slot;
static Slot g_cache[1u << CACHE_BITS];

static void* default_missing(uint32_t guest)
{
    fprintf(stderr, "wii_func_lookup: no recompiled function at 0x%08X\n", guest);
    abort();
}
wii_func_missing_fn wii_func_missing_hook = default_missing;

static int cmp_entry(const void* a, const void* b)
{
    const Entry* x = (const Entry*)a; const Entry* y = (const Entry*)b;
    if (x->guest != y->guest) return x->guest < y->guest ? -1 : 1;
    return x->order < y->order ? -1 : x->order > y->order;   /* later registration sorts last */
}

int wii_funcs_init(const uint32_t* guest, void* const* host, size_t n)
{
    size_t i, w = 0;
    Entry* t = (Entry*)malloc((n ? n : 1) * sizeof(Entry));
    if (!t) return 0;
    for (i = 0; i < n; i++) { t[i].guest = guest[i]; t[i].host = host[i]; t[i].order = i; }
    qsort(t, n, sizeof(Entry), cmp_entry);
    for (i = 0; i < n; i++) {
        if (w && t[w - 1].guest == t[i].guest) t[w - 1] = t[i];
        else t[w++] = t[i];
    }
    free(g_tab);
    g_tab = t; g_n = w;
    /* empty slots hold an address that belongs to another slot, so no lookup can ever match one */
    for (i = 0; i < (1u << CACHE_BITS); i++) { g_cache[i].guest = i ? 0 : 0xFFFFFFFFu; g_cache[i].host = NULL; }
    return 1;
}

size_t wii_funcs_count(void) { return g_n; }

void* wii_func_find(uint32_t guest)
{
    size_t lo = 0, hi = g_n;
    Slot* c = &g_cache[(guest >> 2) & ((1u << CACHE_BITS) - 1)];
    if (c->guest == guest) return c->host;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (g_tab[mid].guest < guest) lo = mid + 1; else hi = mid;
    }
    if (lo < g_n && g_tab[lo].guest == guest) { c->guest = guest; c->host = g_tab[lo].host; return c->host; }
    return NULL;
}

static __attribute__((noinline)) void* lookup_slow(uint32_t guest)
{
    void* h = wii_func_find(guest);
    return h ? h : wii_func_missing_hook(guest);
}

void* wii_func_lookup(uint32_t guest)              /* every indirect call of the game: keep the hit path a few instructions */
{
    const Slot* c = &g_cache[(guest >> 2) & ((1u << CACHE_BITS) - 1)];
    if (__builtin_expect(c->guest == guest, 1)) return c->host;
    return lookup_slow(guest);
}
