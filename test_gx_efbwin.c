/* test_gx_efbwin.c - gx_efbwin.h: every rectangle of the EFB through the two textures of 256 rows reads the texels it read through the
 * 512 x 512 texture, never beyond the target's memory. Host: gcc -std=c11 -I3ds/launcher/source */
#include <math.h>
#include <stdio.h>
#include "gx_efbwin.h"
static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; if (fails < 20) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } } while (0)

/* the row in memory (counted from the target's start) the PICA reads for texture row r (0 = t 0 = the end of the texture's memory) */
static int mem_row(int pix_h, int first, int rows, int r) { return (int)(gxw_offset(pix_h, first, rows, 2048) / 2048) + rows - 1 - r; }

int main(void)
{
    const int H = 264, R = GXW_ROWS;
    for (int first = 0; first <= H - R; first += H - R)
        for (int r = 0; r < R; r++) {
            const int m = mem_row(H, first, R, r);
            CHECK(m >= 0 && m < H, "row %d of the texture at %d: memory row %d", r, first, m);
            CHECK(m == H - 1 - (first + r), "row %d of the texture at %d is target row %d, not %d", r, first, H - 1 - m, first + r);
        }
    int two = 0;
    for (int y0 = 0; y0 < 528; y0 += 4) for (int y1 = y0 + 4; y1 <= 528; y1 += 4) {
        const float hi = 264.0f - y0 / 2.0f, lo = 264.0f - y1 / 2.0f;
        GxWin w[2] = {{-1, 0, 0}, {-1, 0, 0}};
        const int n = gxw_parts(H, lo, hi, w);
        CHECK(n == 1 || n == 2, "%d parts", n);
        CHECK(w[0].lo == lo && w[n - 1].hi == hi && (n == 1 || w[0].hi == w[1].lo), "lines %d-%d: the parts leave something out", y0, y1);
        two += n == 2;
        for (int i = 0; i < n; i++) {
            CHECK(w[i].first == 0 || w[i].first == H - R, "texture %d", w[i].first);
            CHECK(w[i].lo < w[i].hi, "empty part");
            /* the filter's half row beyond must not be clamped, except at the target's own edges */
            CHECK(w[i].lo - 0.5f >= w[i].first || w[i].lo == 0, "lines %d-%d: below texture %d", y0, y1, w[i].first);
            CHECK(w[i].hi + 0.5f <= w[i].first + R || w[i].hi == H, "lines %d-%d: above texture %d", y0, y1, w[i].first);
            for (int k = 0; k <= 4; k++) {
                const float v = w[i].lo + (w[i].hi - w[i].lo) * k / 4, t = gxw_t(v, w[i].first, R);
                CHECK(t >= 0 && t <= 1 && fabsf(t * R + w[i].first - v) < 1e-3f, "row %f: t %f", v, t);
            }
        }
    }
    CHECK(two > 0, "no rectangle in two parts");
    GxWin w[2];
    CHECK(gxw_parts(H, 264 - 228, 264, w) == 1, "the picture (640 x 456 at line 0) in two parts");       /* every frame's copies: one quad */
    CHECK(gxw_parts(H, 264 - 244, 264 - 228, w) == 1, "the coins' corner (line 456) in two parts");
    CHECK(gxw_parts(256, 0, 256, w) == 1 && w[0].first == 0, "a target of 256 rows");
    printf("gx_efbwin: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
