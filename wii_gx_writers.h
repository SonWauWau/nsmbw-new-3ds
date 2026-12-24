/* wii_gx_writers.h - host tool, included by wii_launcher.cpp: --gx-writers FILE (needs the flat-RAM build and the GX thread).
 *
 * Question it answers: if the game did NOT wait for the GX thread in GXDrawDone, which of its stores would change data the
 * GX thread may still have to read? At every GXDrawDone the GX thread is waited for as usual (so nothing goes wrong), then
 * every guest RAM range it read since the GXDrawDone before is write-protected (mprotect). Each store into such a range until
 * the next GXDrawDone is caught (SIGSEGV), recorded with its call chain, let through by a single step (SIGTRAP) and the page
 * is protected again. Stores next to a range on the same page are let through the same way and not counted.
 * FILE: "anchor ADDR" and per (kind, chain) "KIND count windows first_window first_retrace min_stores addr | return addresses";
 * tools/gx_writers.py names them. min_stores: counted hits before this one in its window at the earliest (0: was the first). */
#include <algorithm>
#include <csignal>
#include <execinfo.h>
#include <map>
#include <sys/mman.h>
#include <unordered_set>
#include <ucontext.h>
#include <vector>

static const char* g_gw_path;
struct GwRange { uint32_t off, len; int kind; };
struct GwHit { unsigned long long n; uint32_t windows, first_window, first_retrace, last_window, min_order, addr; };
static unsigned g_gw_keep = 1;                          /* --gx-writers-keep N: what was read stays protected for N GXDrawDones */
static std::vector<GwRange> g_gw_old[8];                /* protected, by age */
static std::map<std::vector<void*>, std::pair<unsigned long long, unsigned long long>> g_gw_dd;   /* GXDrawDone callers: calls, stream bytes since the one before */
static uint64_t g_gw_bytes0;
static std::vector<GwRange> g_gw_new, g_gw_cur;          /* read since the last GXDrawDone (GX thread); protected now */
static std::unordered_set<uint64_t> g_gw_seen;           /* of g_gw_new */
static uint8_t* g_gw_kind;                              /* per guest byte (offset from 0x80000000): kind of the protected range, 0 none */
static uint8_t* g_gw_page;                              /* per page: 1 protected */
static std::map<std::vector<void*>, GwHit> g_gw_hits[8];
static uint32_t g_gw_retrace, g_gw_window, g_gw_order, g_gw_windows_hit;
static unsigned long long g_gw_neighbours, g_gw_ranges;
static const uint32_t kGwSize = 0x05200000u + 0x10000u;  /* MEM1 hole MEM2: offsets from 0x80000000 in the flat block */
static struct { uint8_t* page[4]; int n; } g_gw_open;    /* pages open for the store being stepped */
static uint8_t* gw_base() { return WII_FLAT_PTR(0x80000000u); }

static void gw_read(const uint8_t* p, uint32_t len, int kind)     /* GX thread: gx_ram */
{
    if (!g_gw_path || !p || !len) return;
    const uint32_t off = (uint32_t)(p - gw_base());
    if (off + len > kGwSize) return;
    if (g_gw_seen.insert((uint64_t)off << 32 | len).second) g_gw_new.push_back({ off, len, kind });
}
static void gw_segv(int sig, siginfo_t* si, void* ucv)
{
    ucontext_t* uc = (ucontext_t*)ucv;
    uint8_t* a = (uint8_t*)si->si_addr;
    const uintptr_t off = (uintptr_t)(a - gw_base());
    if (off >= kGwSize || !g_gw_page[off >> 12] || g_gw_open.n == 4) { std::signal(sig, SIG_DFL); return; }   /* a real crash */
    int kind = 0;
    for (unsigned i = 0; i < 8 && off + i < kGwSize && !kind; i++) kind = g_gw_kind[off + i];
    if (kind) {
        void* bt[40]; const int n = backtrace(bt, 40);
        std::vector<void*> chain;
        chain.push_back((void*)uc->uc_mcontext.gregs[REG_RIP]);
        for (int i = 3; i < n; i++) chain.push_back(bt[i]);       /* 0: here, 1: the signal frame, 2: the store */
        GwHit& h = g_gw_hits[kind][chain];
        if (!h.n) { h.first_window = g_gw_window; h.first_retrace = g_gw_retrace; h.min_order = ~0u; h.addr = 0x80000000u + (uint32_t)off; h.last_window = ~0u; }
        if (h.last_window != g_gw_window) { h.windows++; h.last_window = g_gw_window; if (g_gw_order < h.min_order) { h.min_order = g_gw_order; h.addr = 0x80000000u + (uint32_t)off; } }
        h.n++;
        if (!g_gw_order++) g_gw_windows_hit++;
    } else g_gw_neighbours++;
    uint8_t* page = (uint8_t*)((uintptr_t)a & ~(uintptr_t)4095);
    mprotect(page, 4096, PROT_READ | PROT_WRITE);
    g_gw_open.page[g_gw_open.n++] = page;
    uc->uc_mcontext.gregs[REG_EFL] |= 0x100;             /* one instruction */
}
static void gw_trap(int, siginfo_t*, void* ucv)
{
    ucontext_t* uc = (ucontext_t*)ucv;
    for (int i = 0; i < g_gw_open.n; i++) mprotect(g_gw_open.page[i], 4096, PROT_READ);
    g_gw_open.n = 0;
    uc->uc_mcontext.gregs[REG_EFL] &= ~0x100ll;
}
static void gw_pages(const std::vector<GwRange>& v, int on)
{
    static std::vector<uint32_t> pages; pages.clear();
    for (const GwRange& r : v)
        for (uint32_t k = r.off >> 12; k <= (r.off + r.len - 1) >> 12; k++) if (g_gw_page[k] != on) { g_gw_page[k] = (uint8_t)on; pages.push_back(k); }
    std::sort(pages.begin(), pages.end());
    for (size_t i = 0; i < pages.size();) {
        size_t j = i + 1; while (j < pages.size() && pages[j] == pages[j - 1] + 1) j++;
        mprotect(gw_base() + ((size_t)pages[i] << 12), (j - i) << 12, on ? PROT_READ : PROT_READ | PROT_WRITE);
        i = j;
    }
}
static void gw_window()                                  /* game thread, right after the GX thread has caught up in GXDrawDone */
{
    if (!g_gw_path) return;
    {
        void* bt[24]; const int n = backtrace(bt, 24);
        auto& d = g_gw_dd[std::vector<void*>(bt + (n > 2 ? 2 : 0), bt + n)];
        d.first++; d.second += wii_gxthread_stats()->bytes - g_gw_bytes0; g_gw_bytes0 = wii_gxthread_stats()->bytes;
    }
    gw_pages(g_gw_cur, 0);
    for (const GwRange& r : g_gw_cur) std::memset(g_gw_kind + r.off, 0, r.len);
    const unsigned keep = g_gw_keep < 1 ? 1 : g_gw_keep > 8 ? 8 : g_gw_keep;
    for (unsigned i = keep - 1; i; i--) g_gw_old[i].swap(g_gw_old[i - 1]);
    g_gw_old[0] = g_gw_new;
    g_gw_new.clear();
    for (unsigned i = 0; i < keep; i++) g_gw_new.insert(g_gw_new.end(), g_gw_old[i].begin(), g_gw_old[i].end());
    g_gw_cur.swap(g_gw_new); g_gw_new.clear(); g_gw_seen.clear();
    for (const GwRange& r : g_gw_cur) std::memset(g_gw_kind + r.off, r.kind & 7, r.len);
    g_gw_ranges += g_gw_cur.size();
    g_gw_window++; g_gw_order = 0;
    gw_pages(g_gw_cur, 1);
}
static void gw_start()
{
    if (!g_gw_path) return;
    void* bt[4]; backtrace(bt, 4);                       /* loads libgcc now, not in the handler */
    g_gw_kind = (uint8_t*)std::calloc(1, kGwSize + 64); g_gw_page = (uint8_t*)std::calloc(1, (kGwSize >> 12) + 2);
    struct sigaction sa; std::memset(&sa, 0, sizeof sa);
    sa.sa_flags = SA_SIGINFO; sa.sa_sigaction = gw_segv; sigaction(SIGSEGV, &sa, nullptr);
    sa.sa_sigaction = gw_trap; sigaction(SIGTRAP, &sa, nullptr);
}
extern "C" int wii_launcher_main(int argc, char** argv);
static void gw_stop()
{
    if (!g_gw_path) return;
    gw_pages(g_gw_cur, 0);
    FILE* f = std::fopen(g_gw_path, "w");
    if (!f) { std::printf("gx writers: cannot write %s\n", g_gw_path); return; }
    std::fprintf(f, "anchor %lx\nwindows %u hit %u ranges %llu neighbours %llu\n", (unsigned long)(uintptr_t)&wii_launcher_main, g_gw_window, g_gw_windows_hit, g_gw_ranges, g_gw_neighbours);
    for (const auto& e : g_gw_dd) {
        std::fprintf(f, "drawdone %llu %llu 0 0 0 0 |", e.second.first, e.second.second / (e.second.first ? e.second.first : 1));
        for (void* p : e.first) std::fprintf(f, " %lx", (unsigned long)(uintptr_t)p);
        std::fprintf(f, "\n");
    }
    for (int k = 0; k < 8; k++) for (const auto& e : g_gw_hits[k]) {
        const GwHit& h = e.second;
        std::fprintf(f, "%s %llu %u %u %u %u %08X |", k == 1 ? "texture" : k == 2 ? "tlut" : k == 3 ? "vertex" : k == 4 ? "xfload" : k == 5 ? "dlist" : "?", h.n, h.windows, h.first_window, h.first_retrace, h.min_order, h.addr);
        for (void* p : e.first) std::fprintf(f, " %lx", (unsigned long)(uintptr_t)p);
        std::fprintf(f, "\n");
    }
    std::fclose(f);
    std::printf("gx writers: %u GXDrawDone windows, %u with a store into data the GX thread had read; %s\n", g_gw_window, g_gw_windows_hit, g_gw_path);
}
