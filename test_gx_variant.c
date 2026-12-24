/* test_gx_variant.c - gx_variant.h (start-up test of the GPU transform) against a small model of the 3DS: a GPU that
 * draws right, draws nothing or stops with each way, probes that come late, and starts in a row through the log.
 *   gcc -std=c11 -I3ds/launcher/source test_gx_variant.c -o t && ./t */
#include "gx_variant.h"
#include <stdio.h>
static int checks, failed;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (failed++ < 20) { printf("FAIL line %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } } while (0)

enum { DRAWS, BLANK, STOPS, FREEZES };        /* FREEZES: the whole console, no further retrace */
typedef struct Run { char log[4096]; int way, tried, order[8], hang_seen, frozen, probes_cpu; unsigned over; } Run;
static void out(Run* r, const char* s) { strncat(r->log, s, sizeof r->log - strlen(r->log) - 1); }

/* one start of the game: what main.c does with gxv_step, on a model GPU. delay: retraces a probe takes; blankref: the
 * CPU transform shows nothing either; quit: START + SELECT at that retrace (0: never) */
static void start(Run* r, const char* prev, const char* id, const int gpu[GXV_N], unsigned delay, int blankref, unsigned quit)
{
    static GxvTest t;
    static uint8_t pic[GXV_SIG], white[GXV_SIG], got[GXV_SIG];
    memset(&t, 0, sizeof t); memset(r, 0, sizeof *r);
    for (int i = 0; i < GXV_SIG; i++) { white[i] = 230; pic[i] = (uint8_t)(i % 7 ? 230 : 60 + i % 50); }
    gxv_parse(prev, strlen(prev), id, t.skip);
    char line[80];
    snprintf(line, sizeof line, "other line\nGXTEST id %s\n", id); out(r, line);
    for (int k = 0; k < GXV_N; k++) if (t.skip[k]) { snprintf(line, sizeof line, "GXTEST hang %s\n", gxv_ways[k].id); out(r, line); }
    int xf = -1, stopped = 0, have = 0, content = 0, dead_way = -1; unsigned stop_at = 0, probe_at = 0, last_switch = 0;
    r->way = -2;
    for (unsigned c = 1; c <= 400; c++) {
        if (quit && c == quit) { if (t.state == GXV_TRY && !stopped) out(r, "GXTEST quit\n"); return; }
        if (xf >= 0 && !stopped && (gpu[xf] == STOPS || gpu[xf] == FREEZES)) {
            if (gpu[xf] == FREEZES) { r->frozen = 1; return; }
            stopped = 1; stop_at = c; dead_way = xf;
        }
        const int stuck = stopped && c >= stop_at + 91;               /* 1.5 s at 60/s */
        if (probe_at && !have && c >= probe_at + delay && !stopped) {
            have = 1;
            const int shows = xf < 0 ? !blankref : gpu[xf] == DRAWS;
            memcpy(got, shows ? pic : white, sizeof got); content = shows ? 5000 : 0;
        }
        const int st0 = t.state, w0 = t.way;
        const int a = gxv_step(&t, c, have, content, got, stuck);
        if (a & GXV_PROBE) { CHECK(c == t.from + GXV_SETTLE && c >= last_switch + GXV_SETTLE, "probe at %u, switch at %u", c, last_switch); probe_at = c; have = 0; if (xf < 0) r->probes_cpu++; }
        if (a & GXV_RESULT) {
            CHECK(st0 == GXV_TRY && t.last == w0, "result for way %d, under test %d", t.last, w0);
            static const char* const word[] = {"", "ok", "no", "no", "hang", ""};
            snprintf(line, sizeof line, "GXTEST %s %s\n", word[t.result[t.last]], gxv_ways[t.last].id); out(r, line);
            if (t.result[t.last] == GXV_R_HANG) { r->hang_seen = 1; CHECK(dead_way == t.last, "blames way %d, stopped with %d", t.last, dead_way); }
        }
        if (a & GXV_SWITCH) {
            xf = t.way; last_switch = c; probe_at = 0; have = 0;
            if (t.state == GXV_TRY) {
                CHECK(!t.skip[t.way], "tries way %d although it stopped the GPU", t.way);
                r->order[r->tried++] = t.way;
                snprintf(line, sizeof line, "GXTEST try %s\n", gxv_ways[t.way].id); out(r, line);
            }
        }
        if (a & GXV_END) { r->way = t.way; r->over = c; CHECK(t.state == GXV_DONE, "end without DONE"); }
        if (t.state == GXV_DONE && !r->over) CHECK(0, "done without END");
    }
}

int main(void)
{
    static Run a, b;
    const char* id = "12345678 Dec 22 2026 20:00:00";
    /* every combination of what the 4 ways do: draws / blank / stops / freezes; starts in a row through the log */
    for (int m = 0; m < 1 << 2 * GXV_N; m++) {
        int gpu[GXV_N], bad = 0, first_ok = -1;
        for (int k = 0; k < GXV_N; k++) { gpu[k] = m >> 2 * k & 3; }
        for (int k = GXV_N - 1; k >= 0; k--) if (gpu[k] == DRAWS) first_ok = k;
        for (int k = 0; k < (first_ok < 0 ? GXV_N : first_ok); k++) bad += gpu[k] == STOPS || gpu[k] == FREEZES;
        for (unsigned delay = 1; delay <= 3; delay += 2) {
            start(&a, "", id, gpu, delay, 0, 0);
            int starts = 1;
            while ((a.frozen || a.hang_seen) && starts < 8) { start(&b, a.log, id, gpu, delay, 0, 0); a = b; starts++; }
            CHECK(starts == bad + 1, "m %d: %d starts, %d ways stop the GPU", m, starts, bad);
            CHECK(a.way == first_ok, "m %d: way %d stays, %d draws right first", m, a.way, first_ok);
            CHECK(a.over && a.over <= GXV_LAST, "m %d: over at %u", m, a.over);
            CHECK(a.probes_cpu == 1, "m %d: %d references", m, a.probes_cpu);
            /* and it stays like that at the next start */
            start(&b, a.log, id, gpu, delay, 0, 0);
            CHECK(!b.hang_seen && !b.frozen && b.way == first_ok, "m %d: next start: way %d, stopped %d", m, b.way, b.hang_seen);
        }
    }
    const int all[GXV_N] = {DRAWS, DRAWS, DRAWS, DRAWS}, st[GXV_N] = {STOPS, DRAWS, DRAWS, DRAWS};
    CHECK(gxv_ways[0].stream && gxv_ways[0].fold && gxv_ways[0].direct && !gxv_ways[0].layout, "the first way is not the fastest");
    for (int k = 1; k < GXV_N; k++) {            /* each way does less than the one before; what worked on the 2DS is among them */
        CHECK(!gxv_ways[k].stream && gxv_ways[k].fold <= gxv_ways[k - 1].fold && gxv_ways[k].direct <= gxv_ways[k - 1].direct, "way %d", k);
        CHECK(gxv_ways[k].stream + gxv_ways[k].fold + gxv_ways[k].direct + 1 == gxv_ways[k - 1].stream + gxv_ways[k - 1].fold + gxv_ways[k - 1].direct, "way %d leaves out more than one thing", k);
    }
    start(&a, "", id, all, 1, 0, 0);
    CHECK(a.tried == 1 && a.order[0] == 0 && a.way == 0 && a.over < 140, "a good first way: %d tried, over at %u", a.tried, a.over);
    CHECK(strstr(a.log, "GXTEST try 0s\nGXTEST ok 0s\n") != NULL, "log: %s", a.log);
    start(&a, "", id, all, 1, 1, 0);
    CHECK(a.tried == 0 && a.way == GXV_CPU, "no reference picture: %d tried, way %d", a.tried, a.way);
    start(&a, "", id, all, 500, 0, 0);
    CHECK(a.tried == 0 && a.way == GXV_CPU && a.over && a.over <= GXV_LAST, "no probe ever comes: %d tried, way %d", a.tried, a.way);
    /* START + SELECT in the middle of a try: not the GPU's fault */
    start(&a, "", id, all, 1, 0, 115);
    CHECK(strstr(a.log, "GXTEST try 0s\nGXTEST quit\n") != NULL, "quit log: %s", a.log);
    start(&b, a.log, id, all, 1, 0, 0);
    CHECK(b.way == 0, "after a quit: way %d", b.way);
    /* another build: everything counts again */
    start(&a, "", id, st, 1, 0, 0);
    CHECK(a.hang_seen && a.way == GXV_CPU && a.tried == 1, "stop: way %d, %d tried", a.way, a.tried);
    start(&b, a.log, "12345678 Dec 23 2026 20:00:00", all, 1, 0, 0);
    CHECK(b.way == 0, "another build: way %d", b.way);
    start(&b, a.log, id, all, 1, 0, 0);
    CHECK(b.way == 1, "same build: way %d", b.way);
    /* parser */
    int s[GXV_N];
    static const struct { const char* log; int s[GXV_N]; } p[] = {          /* 0s 0f 0d 0c */
        {"", {0}}, {"GXTEST hang 0d\n", {0}},
        {"GXTEST id X\nGXTEST try 0d\nGXTEST ok 0d\n", {0}}, {"GXTEST id X\nGXTEST try 0d\nGXTEST ok 0d\nstuff\nGXTEST hang 0d\n", {0, 0, 1}},
        {"GXTEST id X\r\nGXTEST hang 0d\r\nGXTEST try 0c", {0, 0, 1, 1}}, {"GXTEST id X\nGXTEST try 0f\nGXTEST no 0f\nGXTEST try 0c\n", {0, 0, 0, 1}},
        {"GXTEST id X\nsay GXTEST hang 0d\nGXTEST hang 0\nGXTEST hang\nGXTEST hangs 0c\n", {0}},
        {"GXTEST id X\nGXTEST hang 0d\nGXTEST id Y\n", {0}}, {"GXTEST id XX\nGXTEST hang 0d\n", {0}},
        {"GXTEST id X\nGXTEST try 0d\nGXTEST quit\nGXTEST hang 0c", {0, 0, 0, 1}}, {"GXTEST id X\nGXTEST try 0s\n", {1}}, {"GXTEST id X\nGXTEST hang 0s\nGXTEST try 0f\nGXTEST ok 0f\n", {1}},
    };
    for (unsigned i = 0; i < sizeof p / sizeof p[0]; i++) {
        gxv_parse(p[i].log, strlen(p[i].log), "X", s);
        for (int k = 0; k < GXV_N; k++) CHECK(s[k] == p[i].s[k], "log %u: way %s: %d", i, gxv_ways[k].id, s[k]);
    }
    printf("gx_variant.h: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
