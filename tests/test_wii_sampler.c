/* wii_sampler: function lookup, LR self attribution, guest stack walk (PPC EABI back chain), area split, windows,
 * bad frames. Fake context = a struct with lr / r1 at known offsets (the launcher passes offsetof(PPCContext, ...)). */
#include "wii_sampler.h"
#include "wii_mem.h"
#include "wii_prof.h"
#include <stdio.h>
#include <string.h>

static uint8_t m1[WII_MEM1_MAP_SIZE], m2[WII_MEM2_SIZE];
static int ok, bad;
#define CHECK(c, m) do { if (c) ok++; else { bad++; printf("FAIL %s (line %d)\n", m, __LINE__); } } while (0)
typedef struct { uint64_t pad; uint64_t lr; uint32_t pad2; uint32_t r1; } FakeCtx;   /* r1: low half first (LE) */
static FakeCtx ctx;
static uint64_t t;
static uint64_t clk(void) { return t; }
static void be32(uint32_t a, uint32_t v) { wii_store_u32(a, v); }
static double pct_of(uint32_t f)
{
    uint32_t a[16]; double p[16];
    const unsigned n = wii_sampler_top_self(a, p, 16);
    for (unsigned i = 0; i < n; i++) if (a[i] == f) return p[i];
    return 0;
}
static int report_has(const char* needle, int window)
{
    static char buf[1 << 16];
    FILE* f = fmemopen(buf, sizeof buf, "w");
    wii_sampler_report(f, "", window, 10);
    fclose(f);
    return strstr(buf, needle) != NULL;
}

int main(void)
{
    wii_mem_init(m1, m2);
    /* functions: A 80001000, B 80002000, C 80003000, D 80004000 (PPCFuncMapping-like: {guest, host} pairs) */
    static size_t map[] = { 0x80001000u, 0, 0x80002000u, 0, 0x80003000u, 0, 0x80004000u, 0 };
    wii_sampler_init(map, 2, 4);
    CHECK(wii_sampler_func_of(0x80002010u) == 0x80002000u && wii_sampler_func_of(0x80000FFCu) == 0, "lookup");
    CHECK(wii_sampler_func_of(0x80004000u + 0x10000u) == 0 && wii_sampler_func_of(0x80002002u) == 0, "span / alignment");

    wii_sampler_take();                                       /* no layout / ctx yet: counted, nothing else */
    CHECK(report_has("no guest context 100.0%", 0), "no context");
    wii_sampler_reset();
    wii_sampler_layout(offsetof(FakeCtx, lr), offsetof(FakeCtx, r1));
    wii_sampler_ctx = &ctx;
    wii_prof_clock = clk; wii_prof_reset();

    /* stack: D (running, frame 0x80100000) called from C (frame 0x80100040) called from B (0x80100080) from A (0x801000C0).
       saved LR of the function owning frame X sits at back_chain(X) + 4 */
    be32(0x80100000u, 0x80100040u); be32(0x80100044u, 0x80003024u);   /* D's frame -> C, return into C */
    be32(0x80100040u, 0x80100080u); be32(0x80100084u, 0x80002108u);   /* C's frame -> B, return into B */
    be32(0x80100080u, 0x801000C0u); be32(0x801000C4u, 0x80001010u);   /* B's frame -> A */
    be32(0x801000C0u, 0x80100100u); be32(0x80100104u, 0x00000000u);   /* A: caller unknown -> walk ends */
    ctx.r1 = 0x80100000u; ctx.lr = 0x80004044u;                       /* D has called something: LR inside D */
    for (int i = 0; i < 30; i++) wii_sampler_take();
    ctx.lr = 0x80003024u;                                             /* leaf under C (no frame): charged to C */
    ctx.r1 = 0x80100040u;
    for (int i = 0; i < 10; i++) wii_sampler_take();
    CHECK(pct_of(0x80004000u) == 75.0 && pct_of(0x80003000u) == 25.0, "self = function holding LR");
    CHECK(report_has("80003000 100.0%", 1) && report_has("80002000 100.0%", 0) && report_has("80001000 100.0%", 0), "inclusive: whole walked stack");
    CHECK(report_has("80004044 75.0%", 0), "call site = exact LR");
    CHECK(report_has("3.0 guest frames walked", 0) || report_has("2.8 guest frames walked", 0), "frames walked");
    /* the window report above started a new window */
    CHECK(report_has("no samples in this window", 1), "window reset");

    /* areas: only guest code walks */
    wii_prof_enter(WII_PROF_IDLE);
    for (int i = 0; i < 5; i++) wii_sampler_take();
    wii_prof_leave();
    for (int i = 0; i < 15; i++) wii_sampler_take();
    CHECK(report_has("guest code 75.0% idle sleep 25.0%", 1), "area split in the window");

    /* bad frames: back chain going down, pointing outside RAM, LR not code -> walk stops, no crash */
    be32(0x80100000u, 0x800FFFC0u); be32(0x800FFFC4u, 0x80002108u);  /* back chain below the frame (valid LR there) */
    ctx.r1 = 0x80100000u; ctx.lr = 0x80004044u;
    for (int i = 0; i < 4; i++) wii_sampler_take();
    ctx.r1 = 0x7FFFFFF0u; wii_sampler_take();                        /* not RAM */
    ctx.r1 = 0x80100002u; wii_sampler_take();                        /* misaligned */
    be32(0x80100000u, 0x80100040u); be32(0x80100044u, 0x80300000u);  /* LR far from any function */
    ctx.r1 = 0x80100000u; wii_sampler_take();
    CHECK(report_has("0.0 guest frames walked", 1), "invalid frames are not walked");
    CHECK(wii_sampler_samples() == 7 + 20 + 40, "every take counts");

    printf("wii_sampler: %d checks, %d failed\n", ok + bad, bad);
    return bad != 0;
}
