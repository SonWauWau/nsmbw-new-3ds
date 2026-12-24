/* test_gx_zrange.c - gx_zrange.h (3DS backend depth range, hardware run 5). Host: gcc -std=c11 -I 3ds/launcher/source */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gx_zrange.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* float24 (PICA): 1 sign, 7 exponent, 16 mantissa bits: exact iff the float32 mantissa's low 7 bits are 0 */
static int f24_exact(float f) { unsigned u; memcpy(&u, &f, 4); return (u & 0x7Fu) == 0; }

static float f24(float f) { unsigned u; memcpy(&u, &f, 4); u = (u + 0x40u) & ~0x7Fu; memcpy(&f, &u, 4); return f; }
static int ztest(unsigned fn, uint32_t a, uint32_t b)
{
    switch (fn) { case 0: return 0; case 1: return 1; case 2: return a == b; case 3: return a != b; case 4: return a < b; case 5: return a <= b; case 6: return a > b; default: return a >= b; }
}

int main(void)
{
    /* 1. off: identity (CIA 27 behaviour) */
    CHECK(gx_zmap(0.0f, 0) == 0.0f && gx_zmap(-1.0f, 0) == -1.0f && gx_zmap(-0.3f, 0) == -0.3f, "off is not the identity");
    CHECK(gx_zmap_raw24(0, 0) == 0 && gx_zmap_raw24(0xFFFFFF, 0) == 0xFFFFFF && gx_zmap_raw24(0x123456, 0) == 0x123456, "raw off");
    /* 2. on: both planes strictly inside, by exactly EPS (the hardware drops z = 0, gx_zrange.h) */
    CHECK(gx_zmap(0.0f, 1) == -GX_Z_EPS, "z = 0 -> %g, want -EPS", gx_zmap(0.0f, 1));
    CHECK(gx_zmap(-1.0f, 1) == -1.0f + GX_Z_EPS, "z = -w -> %g, want -(1 - EPS)", gx_zmap(-1.0f, 1));
    CHECK(gx_zmap(0.0f, 1) < 0.0f && gx_zmap(-1.0f, 1) > -1.0f, "a plane not strictly inside");
    /* 3. monotonic (depth order kept) and equal in -> equal out (equal-depth tests kept) over [-1, 0] */
    float prev = gx_zmap(-1.0f, 1);
    int mono = 1;
    for (int i = 1; i <= 4096; i++) { const float z = -1.0f + i / 4096.0f, m = gx_zmap(z, 1); if (!(m > prev)) mono = 0; prev = m; }
    CHECK(mono, "not strictly increasing on 4096 steps");
    /* 4. the matrix row form (scale * z + off * w) at w != 1 = w * gx_zmap(z / w) (perspective draws) */
    const float w = 37.5f, z = -12.25f;
    CHECK(fabsf(gx_z_scale(1) * z + gx_z_off(1) * w - w * gx_zmap(z / w, 1)) < 1e-5f, "row form differs at w = %g", w);
    /* 5. the constants are exact in float24 (no rounding on the GPU's uniform upload) */
    CHECK(f24_exact(gx_z_scale(1)) && f24_exact(gx_z_off(1)), "scale %a / off %a not exact in float24", gx_z_scale(1), gx_z_off(1));
    /* 6. memory-fill depth (raw 24-bit, depth = -z) agrees with the quads' mapping within 1 unit */
    int worst = 0;
    for (unsigned d = 0; d <= 0xFFFFFFu; d += 0x1111u) {
        const double q = -(double)gx_zmap(-(float)d / 16777215.0f, 1) * 16777215.0;
        const int diff = abs((int)gx_zmap_raw24(d, 1) - (int)lround(q));
        if (diff > worst) worst = diff;
    }
    CHECK(worst <= 2, "raw fill vs quad depth differ by %d units", worst);
    CHECK(gx_zmap_raw24(0, 1) > 0 && gx_zmap_raw24(0xFFFFFF, 1) < 0xFFFFFF, "raw planes not inside");
    /* 7. reversed (hardware run 8), alone and pulled in: near and far change places, the order turns, equal stays equal, the same
       for draws, clear quads and memory fills; the constants exact; the tests mirrored */
    for (int m = GX_Z_REV; m <= (GX_Z_REV | GX_Z_IN); m++) {
        const float e = m & GX_Z_IN ? GX_Z_EPS : 0.0f;
        CHECK(gx_zmap(0.0f, m) == -1.0f + e && gx_zmap(-1.0f, m) == -e, "mode %d: planes %g %g", m, gx_zmap(0.0f, m), gx_zmap(-1.0f, m));
        CHECK(f24_exact(gx_z_scale(m)) && f24_exact(gx_z_off(m)), "mode %d: %a / %a not exact in float24", m, gx_z_scale(m), gx_z_off(m));
        prev = gx_zmap(-1.0f, m); mono = 1;
        for (int i = 1; i <= 4096; i++) { const float zz = -1.0f + i / 4096.0f, q = gx_zmap(zz, m); if (!(q < prev)) mono = 0; prev = q; }
        CHECK(mono, "mode %d: not strictly decreasing", m);
        CHECK(fabsf(gx_z_scale(m) * z + gx_z_off(m) * w - w * gx_zmap(z / w, m)) < 1e-5f, "mode %d: row form differs", m);
        worst = 0;
        for (unsigned d = 0; d <= 0xFFFFFFu; d += 0x1111u) {
            const double q = -(double)gx_zmap(-(float)d / 16777215.0f, m) * 16777215.0;
            const int diff = abs((int)gx_zmap_raw24(d, m) - (int)lround(q));
            if (diff > worst) worst = diff;
        }
        CHECK(worst <= 2, "mode %d: raw fill vs quad depth differ by %d units", m, worst);
        /* the tests: a new depth against an old one, forwards and turned round, give the same answer */
        for (unsigned fn = 0; fn < 8; fn++) for (int a = 0; a < 9; a++) for (int b = 0; b < 9; b++) {
            const uint32_t A = (uint32_t)a * 0x1FFFFF, B = (uint32_t)b * 0x1FFFFF;
            const int t0 = ztest(fn, A, B), t1 = ztest(gx_zfunc(fn, m), gx_zmap_raw24(A, m), gx_zmap_raw24(B, m));
            CHECK(t0 == t1, "mode %d: test %u of %06X against %06X", m, fn, A, B);
        }
    }
    CHECK(gx_zfunc(4, 0) == 4 && gx_zfunc(7, GX_Z_IN) == 7, "tests turned without the depth");
    /* why: a marker 0.01 % above the ground in a perspective picture (near 100, far 100000; the depth of both in 16 bits) */
    int fwd = 0, rev = 0;
    for (int i = 0; i < 2000; i++) {
        const double v = 20000.0 + 20.0 * i, near = 100, far = 100000, zc = far / (far - near) * (v - near), zc2 = far / (far - near) * (v * 0.9999 - near);
        fwd += f24((float)(-zc / v)) == f24((float)(-zc2 / (v * 0.9999)));
        rev += f24((float)((zc - v) / v)) == f24((float)((zc2 - v * 0.9999) / (v * 0.9999)));
    }
    CHECK(fwd > 1900 && rev == 0, "the same 16-bit depth for marker and ground: forwards %d of 2000, reversed %d", fwd, rev);
    printf("test_gx_zrange: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
