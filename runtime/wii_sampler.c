/* wii_sampler.c - guest-stack sampler (see wii_sampler.h). */
#include "wii_sampler.h"
#include "wii_mem.h"
#include "wii_prof.h"
#include <string.h>

#define FN_CAP 4096u          /* distinct guest functions seen (power of 2); more go to "table full" */
#define SITE_CAP 4096u
#define MAX_WALK 48u          /* guest frames walked per sample */
#define MAX_FUNC_SPAN 0x10000u

const void* volatile wii_sampler_ctx;
static const size_t* g_addrs;
static size_t g_stride, g_n;
static size_t g_lr_off, g_r1_off = (size_t)-1;

typedef struct { uint32_t key, self, incl, self0, incl0; } Fn;      /* *0 = value at the window start */
typedef struct { uint32_t key, n, n0; } Site;
static Fn g_fn[FN_CAP];
static Site g_site[SITE_CAP];
static uint32_t g_area[WII_PROF_N + 1], g_area0[WII_PROF_N + 1];      /* [WII_PROF_N] = no context yet */
static uint32_t g_guest, g_guest0, g_walked, g_walked0, g_full, g_full0;
static unsigned long long g_samples;

void wii_sampler_init(const size_t* guest_addrs, size_t stride_words, size_t n)
{
    g_addrs = guest_addrs; g_stride = stride_words ? stride_words : 1; g_n = n;
}

void wii_sampler_layout(size_t lr_offset, size_t r1_offset) { g_lr_off = lr_offset; g_r1_off = r1_offset; }

void wii_sampler_reset(void)
{
    memset(g_fn, 0, sizeof g_fn); memset(g_site, 0, sizeof g_site);
    memset(g_area, 0, sizeof g_area); memset(g_area0, 0, sizeof g_area0);
    g_guest = g_guest0 = g_walked = g_walked0 = g_full = g_full0 = 0;
    g_samples = 0;
}

unsigned long long wii_sampler_samples(void) { return g_samples; }

uint32_t wii_sampler_func_of(uint32_t a)
{
    if (!g_n || (a & 3u)) return 0;
    size_t lo = 0, hi = g_n;                       /* first start > a */
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if ((uint32_t)g_addrs[mid * g_stride] <= a) lo = mid + 1; else hi = mid;
    }
    if (!lo) return 0;
    const uint32_t f = (uint32_t)g_addrs[(lo - 1) * g_stride];
    return a - f < MAX_FUNC_SPAN ? f : 0;
}

static Fn* fn_slot(uint32_t key)
{
    uint32_t h = (key >> 2) * 2654435761u;
    for (unsigned i = 0; i < 16; i++) {
        Fn* e = &g_fn[(h + i) & (FN_CAP - 1)];
        if (e->key == key) return e;
        if (!e->key) { e->key = key; return e; }
    }
    g_full++;
    return 0;
}

static void site_add(uint32_t key)
{
    uint32_t h = (key >> 2) * 2654435761u;
    for (unsigned i = 0; i < 16; i++) {
        Site* e = &g_site[(h + i) & (SITE_CAP - 1)];
        if (e->key == key) { e->n++; return; }
        if (!e->key) { e->key = key; e->n++; return; }
    }
}

static int load32(uint32_t a, uint32_t* v)
{
    const uint8_t* p = wii_translate(a, 4);
    if (!p) return 0;
    *v = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    return 1;
}

void wii_sampler_take(void)
{
    g_samples++;
    const unsigned area = wii_prof_area_now < WII_PROF_N ? wii_prof_area_now : 0;
    const uint8_t* c = (const uint8_t*)wii_sampler_ctx;
    if (!c || g_r1_off == (size_t)-1 || !g_n) { g_area[WII_PROF_N]++; return; }
    g_area[area]++;
    if (area != WII_PROF_GUEST) return;
    g_guest++;
    uint32_t lr, sp;
    memcpy(&lr, c + g_lr_off, 4);              /* low half of the 64-bit fields (little-endian host / ARM) */
    memcpy(&sp, c + g_r1_off, 4);
    uint32_t seen[MAX_WALK + 1];
    unsigned ns = 0;
    const uint32_t self = wii_sampler_func_of(lr);
    if (self) {
        Fn* e = fn_slot(self);
        if (e) { e->self++; e->incl++; }
        site_add(lr);
        seen[ns++] = self;
    }
    for (unsigned d = 0; d < MAX_WALK; d++) {
        uint32_t next, ret;
        if ((sp & 3u) || !load32(sp, &next) || next <= sp || next - sp > 0x100000u || !load32(next + 4, &ret)) break;
        const uint32_t f = wii_sampler_func_of(ret);
        if (!f) break;
        g_walked++;
        unsigned k = 0;
        while (k < ns && seen[k] != f) k++;
        if (k == ns) {
            seen[ns++] = f;
            Fn* e = fn_slot(f);
            if (e) e->incl++;
        }
        sp = next;
    }
}

typedef struct { uint32_t key, n; } Pair;
static Pair g_sorted[FN_CAP > SITE_CAP ? FN_CAP : SITE_CAP];

/* top n of g_sorted[0..m) by count, moved to the front (selection, n small) */
static unsigned top_n(unsigned m, unsigned n)
{
    if (n > m) n = m;
    for (unsigned i = 0; i < n; i++) {
        unsigned b = i;
        for (unsigned j = i + 1; j < m; j++) if (g_sorted[j].n > g_sorted[b].n) b = j;
        const Pair t = g_sorted[i]; g_sorted[i] = g_sorted[b]; g_sorted[b] = t;
    }
    return n;
}

static void print_list(FILE* f, const char* prefix, const char* title, unsigned n, double total)
{
    for (unsigned i = 0; i < n; i++) {
        if (i % 8 == 0) fprintf(f, "%s%s%s", i ? "\n" : "", prefix, i ? "    " : title);
        fprintf(f, " %08X %.1f%%", (unsigned)g_sorted[i].key, 100.0 * g_sorted[i].n / total);
    }
    if (n) fprintf(f, "\n");
}

unsigned wii_sampler_top_self(uint32_t* addr, double* pct, unsigned n)
{
    unsigned m = 0;
    for (unsigned i = 0; i < FN_CAP; i++)
        if (g_fn[i].key && g_fn[i].self != g_fn[i].self0) { g_sorted[m].key = g_fn[i].key; g_sorted[m++].n = g_fn[i].self - g_fn[i].self0; }
    const double g = g_guest - g_guest0;
    n = top_n(m, n);
    for (unsigned i = 0; i < n; i++) { addr[i] = g_sorted[i].key; pct[i] = g > 0 ? 100.0 * g_sorted[i].n / g : 0; }
    return n;
}

void wii_sampler_report(FILE* f, const char* prefix, int window, unsigned top)
{
    uint32_t area[WII_PROF_N + 1], all = 0;
    for (unsigned i = 0; i <= WII_PROF_N; i++) { area[i] = g_area[i] - (window ? g_area0[i] : 0); all += area[i]; }
    const uint32_t guest = g_guest - (window ? g_guest0 : 0);
    if (!all) { fprintf(f, "%sguest sampler: no samples%s\n", prefix, window ? " in this window" : ""); return; }
    fprintf(f, "%sguest sampler: %u samples (%s):", prefix, (unsigned)all, window ? "since the last report" : "whole run");
    for (unsigned i = 0; i < WII_PROF_N; i++) if (area[i]) fprintf(f, " %s %.1f%%", wii_prof_names[i], 100.0 * area[i] / all);
    if (area[WII_PROF_N]) fprintf(f, " (no guest context %.1f%%)", 100.0 * area[WII_PROF_N] / all);
    const uint32_t walked = g_walked - (window ? g_walked0 : 0), full = g_full - (window ? g_full0 : 0);
    fprintf(f, "; %.1f guest frames walked per guest sample%s\n", guest ? (double)walked / guest : 0.0, full ? " (function table full!)" : "");
    if (guest) {
        unsigned m = 0;
        for (unsigned i = 0; i < FN_CAP; i++) {
            const uint32_t v = g_fn[i].self - (window ? g_fn[i].self0 : 0);
            if (g_fn[i].key && v) { g_sorted[m].key = g_fn[i].key; g_sorted[m++].n = v; }
        }
        print_list(f, prefix, "  self (function holding LR; leaf time goes to its caller), % of guest code:", top_n(m, top), guest);
        m = 0;
        for (unsigned i = 0; i < FN_CAP; i++) {
            const uint32_t v = g_fn[i].incl - (window ? g_fn[i].incl0 : 0);
            if (g_fn[i].key && v) { g_sorted[m].key = g_fn[i].key; g_sorted[m++].n = v; }
        }
        print_list(f, prefix, "  inclusive (on the guest stack), % of guest code:", top_n(m, top), guest);
        m = 0;
        for (unsigned i = 0; i < SITE_CAP; i++) {
            const uint32_t v = g_site[i].n - (window ? g_site[i].n0 : 0);
            if (g_site[i].key && v) { g_sorted[m].key = g_site[i].key; g_sorted[m++].n = v; }
        }
        print_list(f, prefix, "  call sites (exact LR = return address), % of guest code:", top_n(m, top), guest);
    }
    if (window) {
        for (unsigned i = 0; i <= WII_PROF_N; i++) g_area0[i] += area[i];
        g_guest0 += guest; g_walked0 += walked; g_full0 += full;
        for (unsigned i = 0; i < FN_CAP; i++) { g_fn[i].self0 = g_fn[i].self; g_fn[i].incl0 = g_fn[i].incl; }
        for (unsigned i = 0; i < SITE_CAP; i++) g_site[i].n0 = g_site[i].n;
    }
}
