/* test_gx_copysize.c - gx_copysize.h (EFB copy textures in the 3DS's VRAM; 1-1 was grey in CIA 31).
 * Host: gcc -std=c11 -I 3ds/launcher/source */
#include <stdio.h>
#include "gx_copysize.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* libctru vramAlloc: two 3 MB banks, no block across them. Bank A: EFB colour 512x264x4 (gx_efbwin.h; 512x512 up to CIA 44) + top target (240x800 in the wide mode), B: EFB depth */
static long long bank[2];
static void vram_reset(void) { bank[0] = 3072 * 1024 - 512 * 264 * 4 - 240 * 800 * 4; bank[1] = 3072 * 1024 - 512 * 264 * 4; }
static int vram_copy(unsigned w, unsigned h, int on)
{
    unsigned rw, rh;
    gx_copy_dims(w, h, on, &rw, &rh);
    const long long n = 4ll * rw * rh;
    for (int b = 0; b < 2; b++) if (bank[b] >= n) { bank[b] -= n; return 1; }
    return 0;
}
/* what 1-1 holds (gx_replay --null on a dump, 2026-12-20): three 1024x512 and 61 of 32x32 = 6388 KB */
static int level_lost(int on)
{
    int lost = 0;
    vram_reset();
    for (int i = 0; i < 61; i++) lost += !vram_copy(32, 32, on);
    for (int i = 0; i < 3; i++) lost += !vram_copy(1024, 512, on);
    return lost;
}

int main(void)
{
    unsigned w, h;
    for (unsigned a = 8; a <= 1024; a <<= 1) for (unsigned b = 8; b <= 1024; b <<= 1) {
        gx_copy_dims(a, b, 1, &w, &h);
        CHECK(w <= 512 && h <= 256 && w >= 8 && h >= 8, "%ux%u -> %ux%u out of range", a, b, w, h);
        CHECK(!(w & (w - 1)) && !(h & (h - 1)), "%ux%u -> %ux%u not powers of two", a, b, w, h);
        CHECK((a > 512) == (w < a) && (b > 256) == (h < b), "%ux%u -> %ux%u: only sides above the limit may shrink", a, b, w, h);
        gx_copy_dims(a, b, 0, &w, &h);
        CHECK(w == a && h == b, "off changes %ux%u", a, b);
    }
    gx_copy_dims(640, 512, 1, &w, &h);
    CHECK(w == 512 && h == 256, "a row of 640: %ux%u", w, h);
    gx_copy_dims(640, 512, 0, &w, &h);
    CHECK(w == 1024 && h == 512, "a row of 640, not made smaller: %ux%u", w, h);
    gx_copy_dims(1024, 512, 1, &w, &h);
    /* a full-screen copy (640x456 in 1024x512) keeps the resolution the top screen shows: 320x228 */
    CHECK(640 * w / 1024 >= 320 && 456 * h / 512 >= 228, "full-screen copy %ux%u below the screen's resolution", w, h);
    CHECK(level_lost(0) > 0, "the old sizes fit 1-1: the model does not show the bug");
    CHECK(level_lost(1) == 0, "1-1 loses %d copies", level_lost(1));
    CHECK(bank[0] + bank[1] >= 1024 * 1024, "only %lld KB spare in 1-1", (bank[0] + bank[1]) / 1024);
    printf("gx_copysize: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
