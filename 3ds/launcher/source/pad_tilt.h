/* pad_tilt.h - the 3DS's accelerometer -> how far the console is tipped to the right (2026-12-23). Pure, tested on the host (test_3ds_pad.c).
 * The game steers its tilting platforms (1-2: daLiftRemoconSeesaw) with the sideways remote's long axis: 16384 (90 degrees) * the share of
 * gravity along it (dGameKeyCore 800B61A0, KPAD acc_vertical.y). The same share here: gravity along the console's left-right axis. It does not
 * matter how steeply the console is held towards the player, so nothing has to be calibrated. No dead zone here: the game has its own.
 * Raw values: about 512 a g, x+ = left on the D-pad, y+ = out of the lower screen, z+ = up on the D-pad; flat on a table (0, -512, 0). The
 * directions are those the emulators use (Citra's MotionDevice), NOT checked on hardware by us: --tilt-flip turns the sign round, and the log
 * has the raw values. */
#ifndef PAD_TILT_H
#define PAD_TILT_H
#include <stdint.h>
#include <math.h>
#define TILT_SMOOTH 0.1f                /* a poll every 4 ms: 40 ms */
/* *s = the smoothed share (-1..1, + = the right side is lower), kept while the console is shaken or falls. */
static inline void tilt_step(float* s, int x, int y, int z)
{
    const float g = sqrtf((float)x * x + (float)y * y + (float)z * z);
    if (g > 256.0f && g < 768.0f) *s += (-(float)x / g - *s) * TILT_SMOOTH;
}
#endif
