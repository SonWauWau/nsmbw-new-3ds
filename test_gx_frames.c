/* test_gx_frames.c - gx_frames.h (two pictures on their way) and gx_scissor.h, with a model of the queue, the GPU and the screen:
 * the GX thread, the interrupt thread and the display run in a random order, one step at a time. What must never happen: the GX
 * thread writes a slot the GPU still reads, the GPU copies a picture into the buffer that is on the screen or waiting for it, pictures
 * shown in another order, lost, or shown before they are complete. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gx_frames.h"
#include "gx_scissor.h"
static unsigned long long g_fail;
#define NEED(x) do { if (!(x)) { if (g_fail++ < 10) printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)
static uint32_t g_r = 12345;
static unsigned rnd(unsigned n) { g_r ^= g_r << 13; g_r ^= g_r >> 17; g_r ^= g_r << 5; return g_r % n; }

typedef struct { int kind; unsigned slot, lcd, pic; } Cmd;       /* 0: a list of a slot, 1: a picture to a screen buffer, 2: another copy (texels) */
static void model(unsigned steps, int most, unsigned start)
{
    GxFrames f; memset(&f, 0, sizeof f);
    f.sent = f.shown = start;                    /* the counters wrap round */
    static Cmd q[1 << 16];
    unsigned nq = 0, done = 0, lcd_n = 0, cur = 0, slot = 0, lists = 0, pics = 0, shown = 0, twice = 0;
    int in_frame = 0, fresh = 0;                 /* fresh: buffer swapped, the display has not taken it yet */
    unsigned front = 1, lcd_pic[2] = {0, 0}, slot_pic[2] = {~0u, ~0u};
    for (unsigned s = 0; s < steps && nq < (1 << 16) - 64; s++) {
        switch (rnd(4)) {
        case 0:                                  /* the GX thread */
            if (!in_frame) {
                if (gxf_waiting(&f) > (uint32_t)most) break;
                if (gxf_waiting(&f)) twice++;
                if (!gxf_waiting(&f) && done == nq && rnd(3) == 0) { nq = done = 0; cur = 0; }      /* the queue starts anew */
                slot = gxf_slot(&f); in_frame = 1; lists = 0;
                for (unsigned i = done; i < nq; i++) NEED(!(q[i].kind == 0 && q[i].slot == slot));      /* still read */
                slot_pic[slot] = f.sent;
            } else if (lists < 1 + rnd(4)) { q[nq++] = (Cmd){0, slot, 0, f.sent}; lists++; if (rnd(5) == 0) q[nq++] = (Cmd){2, 0, 0, 0}; }
            else {
                const uint32_t n = gxf_send(&f, nq + 1);
                q[nq++] = (Cmd){1, slot, lcd_n, n}; lcd_n ^= 1; in_frame = 0; pics++;
            }
            break;
        case 1:                                  /* the GPU has done one, the interrupt thread hears of it if it was a copy */
            if (done == nq) break;
            cur = done++;
            if (q[cur].kind == 0) NEED(slot_pic[q[cur].slot] == q[cur].pic);
            if (q[cur].kind == 1) {
                NEED(q[cur].lcd != front);       /* not into what is (or will be, once the display takes it) on the screen */
                lcd_pic[q[cur].lcd] = q[cur].pic;
            }
            if (q[cur].kind) {
                uint32_t n; unsigned k = 0;
                while (gxf_show(&f, done, &n)) {
                    NEED(n == start + shown); shown++; k++;
                    front ^= 1; fresh = 1;
                    NEED(lcd_pic[front] == n);
                    gxf_shown(&f);
                }
                NEED(k == (q[cur].kind == 1));
            }
            break;
        case 2: fresh = 0; break;                /* the display's next picture */
        default: break;
        }
        NEED(gxf_waiting(&f) <= (uint32_t)most + 1);
        NEED(pics - shown == gxf_waiting(&f));
    }
    NEED(pics > 100); NEED(shown + 2 >= pics);
    if (most) NEED(twice > pics / 20); else NEED(!twice);
    (void)fresh;
}
int main(void)
{
    for (int i = 0; i < 40; i++) { model(60000, 1, i * 7u); model(60000, 1, 0xFFFFFF00u + (unsigned)i); model(60000, 0, 3); }
    /* the estimate */
    NEED(gxf_left(5, 100, 14, 0) == 9);          /* began with its first list 5 ms ago */
    NEED(gxf_left(20, 3, 14, 0) == 11);          /* its lists waited 17 ms for the picture before it */
    NEED(gxf_left(20, 3, 14, 1) == 25);          /* one more after it */
    NEED(gxf_left(50, 50, 14, 0) == 0);
    /* the scissor: every EFB pixel inside is inside, and at most one more pixel of the target on each side */
    for (int flip = 0; flip < 2; flip++)
    for (int m = 0; m < 2; m++) {
        const int pw = m ? 512 : 320, ph = m ? 512 : 264;
        for (int i = 0; i < 20000; i++) {
            const int x0 = (int)rnd(640), y0 = (int)rnd(528), x1 = x0 + 1 + (int)rnd(640 - (unsigned)x0), y1 = y0 + 1 + (int)rnd(528 - (unsigned)y0);
            uint32_t b[4], v[3];
            NEED(gx_scissor_box(x0, y0, x1, y1, pw, ph, flip, b));
            NEED(b[0] < b[2] && b[1] < b[3] && b[2] <= (uint32_t)pw && b[3] <= (uint32_t)ph);
            const double l = x0 * (double)pw / 640, r = x1 * (double)pw / 640, t = y0 * (double)ph / 528, d = y1 * (double)ph / 528;
            const double lo = flip ? t : ph - d, hi = flip ? d : ph - t;
            NEED(b[0] <= l && b[0] > l - 1 && b[2] >= r && b[2] < r + 1 && b[1] <= lo + 1e-9 && b[1] > lo - 1 && b[3] >= hi - 1e-9 && b[3] < hi + 1);
            gx_scissor_regs(b, v);
            NEED(v[0] == 3 && (v[1] & 0xFFFF) == b[0] && v[1] >> 16 == b[1] && (v[2] & 0xFFFF) == b[2] - 1 && v[2] >> 16 == b[3] - 1);
        }
    }
    uint32_t b[4], v[3];
    NEED(gx_scissor_box(0, 0, 640, 456, 320, 264, 0, b) && b[0] == 0 && b[1] == 36 && b[2] == 320 && b[3] == 264);       /* the picture */
    NEED(gx_scissor_box(0, 456, 640, 528, 320, 264, 0, b) && b[1] == 0 && b[3] == 36);      /* the light maps under it */
    NEED(gx_scissor_box(-5, -5, 9999, 9999, 320, 264, 0, b) && b[0] == 0 && b[1] == 0 && b[2] == 320 && b[3] == 264);
    NEED(!gx_scissor_box(100, 10, 100, 20, 320, 264, 0, b)); gx_scissor_regs(b, v); NEED(v[2] == 0);
    printf(g_fail ? "gx_frames: %llu FAILED\n" : "gx_frames: ok\n", g_fail);
    return g_fail != 0;
}
