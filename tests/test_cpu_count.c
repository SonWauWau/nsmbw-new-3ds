/* test_cpu_count.c - 3ds/launcher/source/cpu_count.h with a made-up processor: rates come out as put in, sleep does not count, counters may wrap,
 * a machine without them says so. */
#include "3ds/launcher/source/cpu_count.h"
#include <string.h>
static unsigned long n_ok, n_bad;
#define CHECK(c, ...) do { if (c) n_ok++; else { n_bad++; printf("FAILED line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static uint32_t ctr[3]; static unsigned ev[2]; static int open_n, close_n, dead, refuse;
static int o(void) { open_n++; return refuse; }
static void cl(void) { close_n++; }
static void e(unsigned a, unsigned b) { ev[0] = a; ev[1] = b; ctr[0] += 12345; ctr[1] += 999; }      /* setting them up disturbs the counts */
static void run(uint32_t cycles) { ctr[2] += cycles; ctr[0] += cycles / 100 * (ev[0] + 1); ctr[1] += cycles / 100 * (ev[1] + 1); }
static void rd(uint32_t v[3]) { if (!dead) ctr[2] += 100; memcpy(v, ctr, sizeof ctr); }
static const CpuCountIo io = {o, cl, e, rd};
int main(void)
{
    static CpuCount c;
    for (int i = 0; i < 50; i++) { cc_sleep(&c, &io); cc_wake(&c, &io); CHECK(cc_retrace(&c, &io) == 0, "off"); }
    CHECK(!open_n && !ctr[2], "off: not a single call");
    for (int pass = 0; pass < 2; pass++) {
        ctr[0] = ctr[1] = ctr[2] = pass ? 0xFFFF0000u : 0;                   /* the second time they wrap */
        c.want = 1;
        int r = 0; unsigned k = 0;
        while (!(r = cc_retrace(&c, &io)) && k < 10000) {
            k++;
            run(4000000); cc_sleep(&c, &io); run(3000000); cc_wake(&c, &io); run(2000000);
            cc_sleep(&c, &io); run(50000); cc_wake(&c, &io);
        }
        CHECK(r == 1 && k == CC_PAIRS * CC_ROUNDS * CC_RETRACES, "ends after %u retraces: %d", k, r);
        CHECK(open_n == pass + 1 && close_n == pass + 1 && !c.on && !c.want, "opened and closed once");
        for (unsigned p = 0; p < CC_PAIRS; p++) {
            const double cy = (double)c.sum[p][2] / c.n[p], a = (double)c.sum[p][0] / c.n[p], b = (double)c.sum[p][1] / c.n[p];
            CHECK(c.n[p] == CC_ROUNDS * CC_RETRACES, "turns %u", c.n[p]);
            CHECK(cy > 5999999 && cy < 6001000, "pair %u: %.0f cycles awake", p, cy);
            CHECK(a == 60000.0 * (cc_pair[p].a + 1) && b == 60000.0 * (cc_pair[p].b + 1), "pair %u: %.0f %.0f", p, a, b);
        }
    }
    char t[2048] = ""; FILE* f = fmemopen(t, sizeof t, "w"); cc_print(&c, f); fclose(f);
    CHECK(strstr(t, "6000 K cycles awake") && strstr(t, "instructions 540.0 K, code lines fetched 60.0 K") && strchr(t, '\n') == t + strlen(t) - 1, "text: %s", t);
    CHECK(cc_retrace(&c, &io) == 0 && !c.on, "stays off");
    dead = 1; c.want = 1; CHECK(cc_retrace(&c, &io) == -1 && !c.on && close_n == 3, "counters that stand still");
    dead = 0; refuse = 1; c.want = 1; CHECK(cc_retrace(&c, &io) == -1 && !c.on && close_n == 3, "refused");
    CHECK(cc_retrace(&c, &io) == 0, "asked once");
    for (unsigned p = 0; p < CC_PAIRS; p++) for (unsigned q = 0; q < p; q++) CHECK(cc_pair[p].a != cc_pair[q].a && cc_pair[p].b != cc_pair[q].b, "same event twice");
    printf("%lu ok, %lu failed\n", n_ok, n_bad);
    return n_bad != 0;
}
