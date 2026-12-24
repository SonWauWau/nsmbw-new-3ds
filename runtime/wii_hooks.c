#include "wii_hooks.h"
#include "wii_mem.h"

static WiiHook* g_hooks;
static size_t   g_count;
void (*wii_hook_first_call)(const WiiHook* h);

void wii_hook_register(WiiHook* h)
{
    h->next = g_hooks;
    g_hooks = h;
    g_count++;
}

static void sort_hooks(void)   /* insertion sort of the list by address; a few hundred hooks at most */
{
    WiiHook* sorted = 0;
    while (g_hooks) {
        WiiHook* h = g_hooks;
        WiiHook** p = &sorted;
        g_hooks = h->next;
        while (*p && (*p)->addr < h->addr) p = &(*p)->next;
        h->next = *p;
        *p = h;
    }
    g_hooks = sorted;
}

WiiHook* wii_hook_first(void) { return g_hooks; }
size_t   wii_hook_count(void) { return g_count; }

WiiHook* wii_hook_find(uint32_t addr)
{
    WiiHook* h;
    for (h = g_hooks; h; h = h->next) if (h->addr == addr) return h;
    return 0;
}

uint32_t wii_fnv1a_guest(uint32_t addr, uint32_t size)
{
    uint32_t h = 2166136261u, i;
    for (i = 0; i < size; i++) { h ^= wii_load_u8(addr + i); h *= 16777619u; }
    return h;
}

int wii_hooks_verify(FILE* log)
{
    int bad = 0;
    WiiHook* h;
    sort_hooks();
    for (h = g_hooks; h; h = h->next) {
        uint32_t got;
        if (h->next && h->next->addr == h->addr) {
            if (log) fprintf(log, "hook %s: two hooks for 0x%08X\n", h->name, h->addr);
            bad++;
            continue;
        }
        if (!wii_translate(h->addr, h->size ? h->size : 1)) {
            if (log) fprintf(log, "hook %s: 0x%08X+0x%X is not in guest RAM\n", h->name, h->addr, h->size);
            bad++;
            continue;
        }
        got = wii_fnv1a_guest(h->addr, h->size);
        if (got != h->fnv) {
            if (log) fprintf(log, "hook %s at 0x%08X: guest code hash 0x%08X, expected 0x%08X (different game build?)\n",
                             h->name, h->addr, got, h->fnv);
            bad++;
        }
    }
    return bad;
}

void wii_hook_called(WiiHook* h)
{
    if (h->calls++ == 0 && wii_hook_first_call) wii_hook_first_call(h);
}
