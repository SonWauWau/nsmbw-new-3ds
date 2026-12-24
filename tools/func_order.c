/* func_order.c - puts the recompiled functions into an order that suits the 3DS's caches, and measures orders with a model (2026-12-23).
 *   func_order SIZES OUT TRACE...
 * SIZES: "guest-address size host-address" of every function (hex; tools/func_order.sh takes them from the 3DS ELF); TRACE: tools/call_order.h
 * OUT: guest addresses, one a line: the functions of the traces in the chosen order (the others stay where they are, behind them).
 *
 * The ARM11 MPCore: instruction cache 16 KB, 4 ways, 32-byte lines; 64-entry TLB, 2 ways, 4 KB pages (what the kernel maps is not known: larger
 * pages would make the TLB part smaller). The code is 13 MB; a frame uses a few thousand functions, scattered over all of it.
 * The model knows only where a function begins, how long it is, and the order of calls and returns: between two calls the next part of the function
 * is read, in all at most CAP bytes. Good for comparing orders, not for times. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
typedef struct { uint32_t guest, size, host, addr; uint32_t calls, order, frames, last; } Fn;
static Fn* fn; static unsigned nfn;
static uint32_t* tr; static size_t ntr;          /* function index + 2, 0 return, 1 retrace */
static uint32_t* seg;                            /* per trace word (a call): the parts the function is read in */
#define CAP 1536u
static int by_guest(const void* a, const void* b) { const uint32_t x = ((const Fn*)a)->guest, y = ((const Fn*)b)->guest; return x < y ? -1 : x > y; }
static int find(uint32_t g) { unsigned lo = 0, hi = nfn; while (lo < hi) { const unsigned m = (lo + hi) / 2; if (fn[m].guest < g) lo = m + 1; else hi = m; } return lo < nfn && fn[lo].guest == g ? (int)lo : -1; }

typedef struct { uint64_t acc, l1, tlb, frames; } Cost;
static Cost measure(void)                        /* the traces with fn[].addr */
{
    enum { SETS = 128, WAYS = 4, TS = 32, TW = 2 };
    static uint32_t c[SETS][WAYS], t[TS][TW]; memset(c, 0xFF, sizeof c); memset(t, 0xFF, sizeof t);
    static struct { uint32_t f, parts, at, per; } st[4096]; int sp = 0;
    Cost k = {0};
    unsigned rnd = 1;
    #define PART() do { if (sp > 0 && sp < 4096) { uint32_t a = st[sp].at, e = a + st[sp].per; const uint32_t top = fn[st[sp].f].addr + fn[st[sp].f].size; if (e > top) e = top; \
        for (uint32_t l = a >> 5; l < (e + 31) >> 5; l++) { k.acc++; uint32_t* s = c[l % SETS]; int h = -1; for (int i = 0; i < WAYS; i++) if (s[i] == l) h = i; \
            if (h < 0) { k.l1++; rnd = rnd * 1103515245u + 12345u; s[(rnd >> 16) % WAYS] = l; \
                const uint32_t p = l >> 7; uint32_t* q = t[p % TS]; if (q[0] == p) {} else if (q[1] == p) { q[1] = q[0]; q[0] = p; } else { k.tlb++; q[1] = q[0]; q[0] = p; } } } \
        st[sp].at = e; } } while (0)
    for (size_t i = 0; i < ntr; i++) {
        if (tr[i] == 1) { k.frames++; continue; }
        if (tr[i]) {
            PART();
            if (++sp >= 4096) { sp = 4095; continue; }
            const uint32_t f = tr[i] - 2, use = fn[f].size < CAP ? fn[f].size : CAP;
            st[sp].f = f; st[sp].at = fn[f].addr; st[sp].per = (use + seg[i] - 1) / seg[i];
        } else { PART(); if (sp > 0) sp--; }
    }
    return k;
}
static void place(const uint32_t* ord, unsigned n, uint32_t at) { for (unsigned i = 0; i < n; i++) { fn[ord[i]].addr = at; at += (fn[ord[i]].size + 3) & ~3u; } }
static void show(const char* name, Cost k)
{
    const double f = k.frames ? (double)k.frames : 1;
    printf("  %-34s %8.0f lines a frame, %7.0f not in the cache (%.1f %%), %6.0f pages not in the TLB\n", name, k.acc / f, k.l1 / f, 100.0 * k.l1 / (k.acc ? k.acc : 1), k.tlb / f);
}
typedef struct { uint32_t a, b; uint64_t w; } Edge;
static int by_w(const void* x, const void* y) { const Edge *p = x, *q = y; return p->w < q->w ? 1 : p->w > q->w ? -1 : p->a != q->a ? (p->a < q->a ? -1 : 1) : p->b < q->b ? -1 : p->b > q->b; }
static int by_ab(const void* x, const void* y) { const Edge *p = x, *q = y; return p->a != q->a ? (p->a < q->a ? -1 : 1) : p->b < q->b ? -1 : p->b > q->b; }
static const double* g_den;
static int by_den(const void* x, const void* y) { const double p = g_den[*(const uint32_t*)x], q = g_den[*(const uint32_t*)y]; return p < q ? 1 : p > q ? -1 : *(const uint32_t*)x < *(const uint32_t*)y ? -1 : 1; }
static void save(const uint32_t* o, unsigned n, const char* what)      /* ALL=PREFIX: every order tried, for tools/line_model.cpp */
{
    const char* p = getenv("ALL"); if (!p) return;
    char b[512]; snprintf(b, sizeof b, "%s_%s", p, what); for (char* c = b + strlen(p); *c; c++) if (*c == ' ' || *c == '%' || *c == ',') *c = '_';
    FILE* f = fopen(b, "w"); if (!f) return;
    for (unsigned i = 0; i < n; i++) fprintf(f, "%08X\n", fn[o[i]].guest);
    fclose(f);
}
static uint32_t* cluster(const Edge* e0, size_t ne, const uint32_t* hot, unsigned nh, uint32_t limit)      /* merges the ends that follow each other most often (Pettis / Hansen, limited) */
{
    uint32_t *head = malloc(nfn * 4), *tail = malloc(nfn * 4), *next = malloc(nfn * 4), *own = malloc(nfn * 4), *sz = malloc(nfn * 4);
    double* den = calloc(nfn, sizeof *den); double* cal = calloc(nfn, sizeof *cal);
    for (unsigned i = 0; i < nfn; i++) { head[i] = tail[i] = own[i] = i; next[i] = ~0u; sz[i] = fn[i].size; cal[i] = fn[i].calls; }
    for (size_t k = 0; k < ne; k++) {
        const uint32_t a = own[e0[k].a], b = own[e0[k].b];
        if (a == b || sz[a] + sz[b] > limit) continue;
        next[tail[a]] = head[b]; for (uint32_t i = head[b]; i != ~0u; i = next[i]) own[i] = a;
        tail[a] = tail[b]; sz[a] += sz[b]; cal[a] += cal[b];
    }
    uint32_t* roots = malloc(nh * 4); unsigned nr = 0;
    for (unsigned i = 0; i < nh; i++) if (own[hot[i]] == hot[i]) roots[nr++] = hot[i];
    for (unsigned i = 0; i < nr; i++) den[roots[i]] = cal[roots[i]] / sz[roots[i]];
    g_den = den; qsort(roots, nr, 4, by_den);
    uint32_t* out = malloc(nh * 4); unsigned n = 0;
    for (unsigned i = 0; i < nr; i++) for (uint32_t k = head[roots[i]]; k != ~0u; k = next[k]) out[n++] = k;
    if (n != nh) { fprintf(stderr, "cluster: %u of %u\n", n, nh); exit(1); }
    free(head); free(tail); free(next); free(own); free(sz); free(den); free(cal); free(roots);
    return out;
}
int main(int argc, char** argv)
{
    if (argc < 4) return 2;
    FILE* f = fopen(argv[1], "r"); if (!f) return 2;
    fn = malloc(200000 * sizeof *fn);
    while (nfn < 200000 && fscanf(f, "%x %x %x", &fn[nfn].guest, &fn[nfn].size, &fn[nfn].host) == 3) { fn[nfn].addr = fn[nfn].host; fn[nfn].calls = 0; fn[nfn].order = ~0u; fn[nfn].frames = fn[nfn].last = 0; nfn++; }
    fclose(f); qsort(fn, nfn, sizeof *fn, by_guest);
    for (int a = 3; a < argc; a++) {
        if (!(f = fopen(argv[a], "rb"))) { perror(argv[a]); return 2; }
        fseek(f, 0, SEEK_END); const size_t n = (size_t)ftell(f) / 4; rewind(f);
        tr = realloc(tr, (ntr + n + 1) * 4); if (fread(tr + ntr, 4, n, f) != n) return 2;
        fclose(f); ntr += n;
    }
    { size_t m = 0; for (size_t i = 0; i < ntr; i++) if (tr[i] < 2 || tr[i] >= 0x80000000u) tr[m++] = tr[i]; ntr = m; }      /* without the branches (tools/line_model.cpp) */
    unsigned miss = 0;
    for (size_t i = 0; i < ntr; i++) if (tr[i] > 1) { const int k = find(tr[i]); if (k < 0) { miss++; tr[i] = 1; } else tr[i] = (uint32_t)k + 2; }
    seg = calloc(ntr + 1, 4);
    { static size_t st[4096]; int sp = 0; for (size_t i = 0; i < ntr; i++) { if (tr[i] > 1) { if (sp) seg[st[sp]]++; if (sp < 4095) sp++; st[sp] = i; seg[i] = 1; } else if (!tr[i] && sp) sp--; } }
    unsigned nh = 0; uint32_t* hot = malloc(nfn * 4); size_t ne = 0; Edge* e = malloc((ntr + 1) * sizeof *e); uint64_t bytes = 0, calls = 0;
    { static uint32_t st[4096]; int sp = 0; for (size_t i = 0; i < ntr; i++) { if (tr[i] > 1) { const uint32_t k = tr[i] - 2; if (!fn[k].calls++) { fn[k].order = nh; hot[nh++] = k; bytes += fn[k].size; } calls++;
        if (sp && st[sp] != k) e[ne++] = (Edge){st[sp], k, 1};
        if (sp < 4095) sp++;
        st[sp] = k; } else if (!tr[i] && sp) sp--; } }
    qsort(e, ne, sizeof *e, by_ab); size_t m = 0; for (size_t i = 0; i < ne; i++) { if (m && e[m - 1].a == e[i].a && e[m - 1].b == e[i].b) e[m - 1].w++; else e[m++] = e[i]; } ne = m;
    qsort(e, ne, sizeof *e, by_w);
    const Cost now = measure();
    printf("%u functions, %u used in the traces (%.2f MB), %.0f calls a frame, %u calls to unknown ones, %llu frames\n", nfn, nh, bytes / 1048576.0, (double)calls / (now.frames ? now.frames : 1), miss, (unsigned long long)now.frames);
    show("as linked now", now);
    uint32_t* best = NULL; double bc = 1e30; const char* bn = "";
    place(hot, nh, 0x100000); { const Cost k = measure(); show("by first use", k); save(hot, nh, "by first use"); bc = (double)k.l1 + 1.5 * (double)k.tlb; best = hot; bn = "by first use"; }
    {                                            /* those of most frames first, then the rest, each by first use */
        uint32_t fr = 1; for (size_t i = 0; i < ntr; i++) if (tr[i] == 1) fr++; else if (tr[i]) { Fn* const q = &fn[tr[i] - 2]; if (q->last != fr) { q->last = fr; q->frames++; } }
        static const int part[] = {50, 10, 3}; static char pn[3][40];
        for (int t = 0; t < 3; t++) {
            uint32_t* o = malloc(nh * 4); unsigned n = 0;
            for (int pass = 0; pass < 2; pass++) for (unsigned i = 0; i < nh; i++) if (((uint64_t)fn[hot[i]].frames * 100 < (uint64_t)fr * (unsigned)part[t]) == pass) o[n++] = hot[i];
            place(o, nh, 0x100000); const Cost k = measure(); snprintf(pn[t], sizeof pn[t], "used in %d %% of the frames first", part[t]); show(pn[t], k); save(o, nh, pn[t]);
            const double c = (double)k.l1 + 1.5 * (double)k.tlb; if (c < bc) { bc = c; best = o; bn = pn[t]; }
        }
    }
    static const uint32_t lim[] = {4096, 16384, 65536, 262144}; static char nm[4][40];
    for (int i = 0; i < 4; i++) {
        uint32_t* o = cluster(e, ne, hot, nh, lim[i]); place(o, nh, 0x100000); const Cost k = measure();
        snprintf(nm[i], sizeof nm[i], "callers with callees, %u KB", (unsigned)lim[i] / 1024); show(nm[i], k); save(o, nh, nm[i]);
        const double c = (double)k.l1 + 1.5 * (double)k.tlb; if (c < bc) { bc = c; best = o; bn = nm[i]; }
    }
    if (strcmp(argv[2], "-")) { if (!(f = fopen(argv[2], "w"))) return 2; for (unsigned i = 0; i < nh; i++) fprintf(f, "%08X\n", fn[best[i]].guest); fclose(f); printf("written: %s, %u functions, %s\n", argv[2], nh, bn); }
    return 0;
}
