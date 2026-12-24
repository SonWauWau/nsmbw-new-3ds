/* test_gx_res.c - gx_res.h (320 or 512 pixels a row, by the GPU's time): simulated scenes, a picture takes base + pixels ms, with noise and
 * outliers; pictures come back two later than their level was chosen (two frames on their way).
 * Host: gcc -std=c11 -I 3ds/launcher/source test_gx_res.c -lm */
#include <stdio.h>
#include <math.h>
#include "gx_res.h"
static unsigned long checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (fails++ < 20) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static unsigned rs = 1;
static float rnd(void) { rs = rs * 1664525u + 1013904223u; return (float)(rs >> 8) / 16777216.0f; }
static float scene(float base, float pix, int level, float noise) { return base + pix * (float)gxr_width(level) / 320.0f + noise * (rnd() - 0.5f) + (rnd() < 0.003f ? 9.0f : 0.0f); }
int main(void)
{
    unsigned sharp = 0, total = 0;
    CHECK(gxr_width(0) == 320 && gxr_width(1) == 512, "widths");
    /* one scene for 5 minutes: the right level, soon, and it stays there */
    for (float at0 = 4; at0 < 22; at0 += 0.5f) for (float share = 0.05f; share < 0.9f; share += 0.07f) {
        GxRes r; gxr_init(&r);
        const float pix = at0 * share, base = at0 - pix, high = base + 1.6f * pix;
        int on = 0, late_on = 0, slow = 0; int q[2] = {0, 0};
        for (int i = 0; i < 18000; i++) {
            const int l = q[i & 1]; q[i & 1] = r.level;
            const float ms = scene(base, pix, l, 0.8f);
            gxr_picture(&r, ms, l);
            on += l; if (i > 9000) late_on += l; slow += l && ms > 16.0f;
        }
        if (high < GXR_COOL - 0.8f) CHECK(on > 13000, "%.1f ms, at 512 %.1f: only %d of 18000 pictures at 512 (cost %.2f)", at0, high, on, r.cost);
        if (at0 > 12.5f) CHECK(on == 0, "%.1f ms at 320: %d pictures at 512", at0, on);
        if (high > 16.0f) CHECK(on < 400 && late_on < 90, "%.1f ms, at 512 %.1f: %d pictures at 512, %d of them late", at0, high, on, late_on);
        CHECK(r.ups + r.downs < 24, "%.1f ms, at 512 %.1f: %u changes in 5 minutes", at0, high, r.ups + r.downs);
        CHECK(slow < 700, "%.1f ms, at 512 %.1f: %d slow pictures", at0, high, slow);
        CHECK(r.cost >= 1.0f && r.cost <= 1.6f, "cost %.2f", r.cost);
        sharp += (unsigned)on; total += 18000;
    }
    /* map, level, map: it follows */
    for (int seed = 1; seed < 200; seed++) {
        GxRes r; gxr_init(&r); rs = (unsigned)seed * 7919u;
        int q[2] = {0, 0}, wrong_map = 0, on_level = 0, n_level = 0;
        for (int part = 0; part < 8; part++) {
            const int map = part & 1; const float base = map ? 13 + 5 * rnd() : 4 + 4 * rnd(), pix = map ? 4 : 1 + 2 * rnd();
            for (int i = 0; i < 2400; i++) {
                const int l = q[i & 1]; q[i & 1] = r.level;
                gxr_picture(&r, scene(base, pix, l, 1.0f), l);
                if (map) wrong_map += l; else { on_level += l; n_level++; }
            }
        }
        CHECK(wrong_map < 4 * 24, "seed %d: %d pictures of the map at 512", seed, wrong_map);
        CHECK(on_level > n_level * 8 / 10, "seed %d: level only %d of %d pictures at 512", seed, on_level, n_level);
    }
    /* nonsense changes nothing */
    { GxRes r; gxr_init(&r); for (int i = 0; i < 500; i++) { gxr_picture(&r, i & 1 ? 0.0f : i & 2 ? 2129.0f : NAN, 0); gxr_picture(&r, 5, 1); } CHECK(r.level == 0 && r.ups == 0, "went up without a picture"); }
    printf("gx_res: %lu checks, %lu failed; %.0f %% of all pictures at 512\n", checks, fails, 100.0 * sharp / total);
    return fails != 0;
}
