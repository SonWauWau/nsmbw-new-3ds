/* test_gx_order.c - gx_order.h: sequences as citro3d and gx_citro.c write them have no fault; every kind of fault, put into such a
 * sequence at a random place, is found and nothing else is reported. The sequences: a frame of draws, changes of the render target
 * (EFB copies), textures, list ends. */
#include "3ds/launcher/source/gx_order.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails; static unsigned long checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (fails++ < 12) { printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } } while (0)
static uint32_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static uint32_t below(uint32_t n) { return rnd() % n; }

static uint32_t buf[1 << 16]; static size_t n;
static void wr(unsigned reg, unsigned mask, uint32_t v) { buf[n++] = v; buf[n++] = reg | mask << 16; }
static void wrn(unsigned reg, const uint32_t* v, unsigned k, int inc) { buf[n++] = v[0]; buf[n++] = reg | 15u << 16 | (k - 1) << 20 | (uint32_t)inc << 31; for (unsigned i = 1; i < k; i++) buf[n++] = v[i]; if (!(k & 1)) buf[n++] = 0; }

/* what is left out, at which occasion of its kind (-1: nothing) */
enum { NONE = -1, NO_FLUSH_TARGET, NO_FLUSH_END, NO_CACHE_CLEAR, READ_SELF, CUT };
static int fault, at, seen;
static int broken(int kind) { return kind == fault && seen++ == at; }
#define EFB 0x3000000u
static int dirty;
static void flush(void) { wr(0x111, 15, 1); wr(0x63, 15, 1); dirty = 0; }
static void set_target(uint32_t a) { if (dirty) { if (!broken(NO_FLUSH_TARGET)) flush(); dirty = 0; } wr(0x110, 15, 1); const uint32_t v[3] = {a + 0x10000, a, 0x1000}; wrn(0x11C, v, 3, 1); }
static void bind(int u, uint32_t a, int clear)
{
    static const uint16_t base[3] = {0x81, 0x91, 0x99};
    const uint32_t v[5] = {rnd(), 64 | 64 << 16, rnd(), 0, a};
    wrn(base[u], v, 5, 1);
    if (clear) wr(0x80, 4, 0x10000);
    else if (below(4)) wr(0x80, 1, below(2) ? 7 : 0x10007);          /* units switched on, the clear bit not set / masked out: empties nothing */
}
static void combiner(int units) { const uint32_t s = units == 0 ? 0x000F000Fu : units == 1 ? 0x0F030F03u : 0x00340034u | 0x0500u; wr(0xC0, 15, s); }
static void draw(void) { wr(0x228, 15, 6); wr(0x22F, 15, 1); wr(0x231, 15, 1); dirty = 1; }
static void list_end(void) { if (dirty) { if (!broken(NO_FLUSH_END)) flush(); dirty = 0; } wr(0x10, 15, 0x12345678); if (below(2)) wr(0x10, 15, 0x12345678); }

static void frame(void)
{
    static const uint16_t all[6] = {0xC0, 0xC8, 0xD0, 0xD8, 0xF0, 0xF8};
    for (int i = 0; i < 6; i++) wr(all[i], 15, 0x000F000F);
    wr(0x80, 1, 7); dirty = 0; set_target(EFB);
    for (int u = 0; u < 3; u++) bind(u, 0x100000u + 0x1000 * below(8), 1);
    uint32_t copies[4]; int nc = 0;
    const unsigned ops = 20 + below(60);
    for (unsigned i = 0; i < ops; i++) switch (below(8)) {
    case 0: list_end(); break;
    case 1: {                                                        /* EFB copy: the target changes, the EFB is read, back again */
        const uint32_t a = 0x3100000u + 0x20000u * below(4);
        set_target(a);
        const int self = broken(READ_SELF);
        combiner(1); bind(0, self ? a : EFB, 1); draw(); set_target(EFB);
        if (nc < 4) copies[nc++] = a;
        const int stale = broken(NO_CACHE_CLEAR);                    /* not emptied since the copy was drawn */
        bind(0, 0x100000u, !stale);                                  /* the EFB is no texture any more */
        if (below(2)) draw();
        bind(0, a, !stale); combiner(1); draw();                     /* read the copy at once */
        bind(0, 0x101000u, 1);
        break; }
    case 2: bind((int)below(3), nc && below(2) ? copies[below((uint32_t)nc)] : 0x100000u + 0x1000 * below(8), 1); break;
    case 3: combiner((int)below(3)); break;
    default: draw(); break;
    }
    if (dirty == 0) draw();
    list_end();
}
int main(void)
{
    static GxOrder g; static const char* const nm[] = {"target", "end", "cache", "self", "form"};
    unsigned long draws = 0, lists = 0; int found[5] = {0, 0, 0, 0, 0};
    for (int it = 0; it < 6000; it++) {
        rs = (uint32_t)it * 2654435761u + 1; n = 0; fault = it % 6 - 1; seen = 0; at = (int)below(3);
        frame();
        memset(&g, 0, sizeof g);
        size_t len = n;
        if (fault == CUT) len = 2 * (1 + below((uint32_t)(n / 2 - 2))) + 1;   /* cut inside a write */
        gx_order_run(&g, buf, buf + len);
        const int hit = fault == CUT ? 1 : fault != NONE && seen > at;
        for (int k = 0; k < GX_ORDER_KINDS; k++) {
            if (fault == CUT) { CHECK(k != GX_ORDER_FORM || g.bad[k] == 1, "frame %d: a cut list was not seen", it); continue; }
            const int want = hit && k == fault;
            CHECK(want ? g.bad[k] >= 1 : g.bad[k] == 0, "frame %d (left out: %d at %d): %s reported %llu times", it, hit ? fault : -1, at, nm[k], (unsigned long long)g.bad[k]);
        }
        if (hit) found[fault]++;
        if (fault == NONE) { draws += g.draws; lists += g.lists; }
    }
    for (int k = 0; k < 5; k++) CHECK(found[k] > 200, "fault %s tried only %d times", nm[k], found[k]);
    printf("gx_order: %lu checks, %d failed; %lu draws and %lu list ends without a fault; faults found: target %d, end %d, cache %d, self %d, form %d\n", checks, fails, draws, lists, found[0], found[1], found[2], found[3], found[4]);
    return fails != 0;
}
