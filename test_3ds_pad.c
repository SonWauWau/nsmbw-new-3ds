/* test_3ds_pad.c - pad_map.h (3DS buttons -> sideways Wii Remote) and hw_pick.h (CPU mode: choice, lost again). */
#include "pad_map.h"
#include "hw_pick.h"
#include "pad_tilt.h"
#include <stdio.h>
static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

int main(void)
{
    static const struct { uint32_t k, w; } one[] = {
        {PAD_DRIGHT, WPAD_BUTTON_DOWN}, {PAD_DLEFT, WPAD_BUTTON_UP}, {PAD_DUP, WPAD_BUTTON_RIGHT}, {PAD_DDOWN, WPAD_BUTTON_LEFT},
        {PAD_CRIGHT, WPAD_BUTTON_DOWN}, {PAD_CLEFT, WPAD_BUTTON_UP}, {PAD_CUP, WPAD_BUTTON_RIGHT}, {PAD_CDOWN, WPAD_BUTTON_LEFT},
        {PAD_A, WPAD_BUTTON_2}, {PAD_B, WPAD_BUTTON_2}, {PAD_X, WPAD_BUTTON_1}, {PAD_Y, WPAD_BUTTON_1},
        {PAD_L, WPAD_BUTTON_A}, {PAD_ZL, WPAD_BUTTON_B}, {PAD_R, WII_INPUT_SHAKE}, {PAD_ZR, WII_INPUT_SHAKE},
        {PAD_START, WPAD_BUTTON_PLUS}, {PAD_SELECT, WPAD_BUTTON_MINUS}, {0, 0}, {1u << 12 | 1u << 13 | 1u << 20, 0},
    };
    for (unsigned i = 0; i < sizeof one / sizeof one[0]; i++) {
        CHECK(pad_to_wii(one[i].k) == one[i].w);
        CHECK(!pad_quit(one[i].k));
    }
    CHECK(pad_to_wii(PAD_DRIGHT | PAD_CRIGHT | PAD_B | PAD_Y) == (WPAD_BUTTON_DOWN | WPAD_BUTTON_2 | WPAD_BUTTON_1));   /* run + jump right */
    CHECK(pad_to_wii(PAD_DRIGHT | PAD_CLEFT) == 0 && pad_to_wii(PAD_CUP | PAD_DDOWN) == 0);       /* opposites cancel */
    CHECK(pad_to_wii(PAD_CUP | PAD_DRIGHT) == (WPAD_BUTTON_RIGHT | WPAD_BUTTON_DOWN));            /* diagonal */
    CHECK(pad_quit(PAD_START | PAD_SELECT) && pad_quit(PAD_START | PAD_SELECT | PAD_A));
    CHECK(pad_to_wii(PAD_START | PAD_SELECT) == 0);
    for (uint32_t k = 0; k < 1u << 16; k++) if (pad_to_wii(k) & ~(uint32_t)(WPAD_CORE_BUTTON_MASK | WII_INPUT_SHAKE)) { CHECK(!"stray bit"); break; }

    /* the launcher's CPU mode was switched off from outside: numbers of hardware run 8 (loop M/s, 256 KB lines/us) */
    CHECK(!hw_mode_lost(158, 31.9, 158, 31.9) && !hw_mode_lost(150, 28, 158, 31.9) && !hw_mode_lost(170, 35, 158, 31.9));
    CHECK(hw_mode_lost(52, 10.4, 158, 31.9));     /* 804 MHz off, L2 still on */
    CHECK(hw_mode_lost(159, 7.2, 158, 31.9));     /* L2 off */
    CHECK(hw_mode_lost(52, 5.0, 158, 31.9));      /* both off */
    CHECK(!hw_mode_lost(52, 5.0, 52, 5.0));       /* 268 MHz was what the test picked */
    CHECK(!hw_mode_lost(52, 5.0, 0, 0));          /* nothing measured yet */

    double a[5] = {9, 1, 5, 200, 3}, b[4] = {4, 1, 3, 2}, c[1] = {7};
    CHECK(hw_median(a, 5) == 5 && hw_median(b, 4) == 2.5 && hw_median(c, 1) == 7 && hw_median(c, 0) == 0);
    const int all[4] = {1, 1, 1, 1}, no3[4] = {1, 1, 1, 0}, none[4] = {0, 0, 0, 0};
    CHECK(hw_pick_mode((double[4]){100, 60, 80, 30}, all) == 3);
    CHECK(hw_pick_mode((double[4]){100, 60, 80, 30}, no3) == 1);
    CHECK(hw_pick_mode((double[4]){50, 70, 49, 90}, all) == 2);        /* 2 best, 0 within 3 %: 2 is preferred */
    CHECK(hw_pick_mode((double[4]){49, 70, 60, 90}, all) == 0);
    CHECK(hw_pick_mode((double[4]){25, 25, 25, 25}, all) == 3);        /* tie (Azahar, or the 60 fps cap) */
    CHECK(hw_pick_mode((double[4]){30, 30, 30, 30.8}, all) == 3 && hw_pick_mode((double[4]){30, 30, 30, 31}, all) == 1);
    CHECK(hw_pick_mode((double[4]){30, 30, 30, 0}, all) == 1);         /* no samples for mode 3 */
    CHECK(hw_pick_mode((double[4]){30, 30, 30, 30}, none) == -1);
    /* tilt: gravity along the left-right axis, x+ = left (pad_tilt.h); held at any angle towards the player */
    for (int pitch = 0; pitch <= 80; pitch += 20) for (int roll = -60; roll <= 60; roll += 15) {
        const double p = pitch * 3.14159265 / 180, r = roll * 3.14159265 / 180;      /* roll > 0: the right side is lower: gravity points to the right = x- */
        const int x = (int)lrint(-512 * sin(r)), y = (int)lrint(-512 * cos(r) * cos(p)), z = (int)lrint(-512 * cos(r) * sin(p));
        float s = 0;
        for (int i = 0; i < 200; i++) tilt_step(&s, x, y, z);
        CHECK(fabs(s - sin(r)) < 0.005);
    }
    { float s = 0; tilt_step(&s, -512, 0, 0); CHECK(s > 0.05f && s < 0.2f);            /* smooth: not at once ... */
      for (int i = 0; i < 25; i++) tilt_step(&s, -512, 0, 0);
      CHECK(s > 0.9f);                                                                 /* ... but there after 0.1 s */
      const float was = s;
      tilt_step(&s, 0, 0, 0); tilt_step(&s, 2000, 900, 100); tilt_step(&s, 100, -50, 0); CHECK(s == was); }      /* no sensor, shaken, falling */
    printf("3DS pad map + hardware picks: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
