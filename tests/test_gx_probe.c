/* test_gx_probe.c - gx_probe.h: which picture leaves out what, and whose time counts. gcc -I3ds/launcher/source test_gx_probe.c */
#include "gx_probe.h"
#include <stdio.h>
static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
int main(void)
{
    static const double cost[GXP_KINDS] = {30, 12, 9, 20, 6, 2};
    for (unsigned late = 0; late < 6; late++) for (int lost = 0; lost < 2; lost++) {        /* a picture's time comes `late` pictures after it began; one never does */
        GxProbe p = {0};
        gxp_time(&p, 16, 5); CHECK(gxp_next(&p) == 0 && !gxp_done(&p) && p.n[0] == 0);      /* off: nothing changes */
        gxp_start(&p);
        unsigned q[8] = {0}, seen[GXP_KINDS] = {0}, n = 0, over = 0, run = 0, was = 99, counted = 0, q100 = 0;
        for (; n < 2000 && !over; n++) {
            const unsigned v = gxp_next(&p), kind = v & 15u;
            CHECK(kind < GXP_KINDS);
            run = kind == was ? run + 1 : 0; was = kind;
            if (v & 16u) { counted++; seen[kind]++; CHECK(run >= GXP_SKIP); }
            if (n == 50) gxp_start(&p);                       /* a second touch while it runs changes nothing */
            q[n % 8] = v;
            if (n == 100) q100 = kind;
            over = (unsigned)gxp_done(&p);
            if (!over && n >= late && !(lost && n - late == 100)) { const unsigned o = q[(n - late) % 8]; gxp_time(&p, o, cost[o & 15u] + (o & 16u ? 0 : 1000)); }
        }
        CHECK(over && !p.on && gxp_next(&p) == 0 && !gxp_done(&p));
        CHECK(n <= GXP_TOTAL + 8 + (lost ? GXP_PATIENCE : 0));
        if (lost) { CHECK(p.due == 1); seen[q100]--; }
        for (int k = 0; k < GXP_KINDS; k++) { CHECK(seen[k] + (unsigned)lost >= GXP_ROUNDS * (GXP_RUN - GXP_SKIP)); CHECK(gxp_mean(&p, k) > cost[k] - 1e-9 && gxp_mean(&p, k) < cost[k] + 1e-9); CHECK(p.n[k] == seen[k]); }
        CHECK(counted - (unsigned)lost == seen[0] + seen[1] + seen[2] + seen[3] + seen[4] + seen[5]);
        gxp_start(&p); CHECK(p.on == 1 && p.n[0] == 0);       /* and again */
    }
    printf("GPU time by kind of work (gx_probe.h): %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
