/*
 * wii_input_script.h - scripted Wii Remote buttons for host runs (launcher --press), to get past title and
 * menu screens without a real input layer. Frames are the guest VI retrace count (__VIRetraceHandler HLE),
 * so a script means the same thing however fast the host runs.
 *
 * Script: comma-separated entries  BUTTONS@START[-END/EVERY][:HOLD]
 *   BUTTONS  one or more of A B 1 2 PLUS MINUS HOME UP DOWN LEFT RIGHT SHAKE TILTR TILTL joined by '+' (case-insensitive);
 *            SHAKE = one shake of the remote per press (WII_INPUT_SHAKE, wii_wpad_shake)
 *            TILTR, TILTL = the remote is tipped to the right / left by 30 degrees while held
 *   START    first retrace the buttons are held
 *   END/EVERY  repeat: press again every EVERY retraces while the press start is <= END
 *   HOLD     retraces each press lasts (default 6, i.e. 0.1 s; must be < EVERY so presses are separate)
 * Example: "A+2@600-6000/120" presses A and 2 for 6 frames at 600, 720, ..., 6000.
 * Buttons of overlapping entries are OR'ed.
 */
#ifndef WII_INPUT_SCRIPT_H
#define WII_INPUT_SCRIPT_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WII_INPUT_SCRIPT_MAX 64
#define WII_INPUT_SCRIPT_DEFAULT_HOLD 6u

void     wii_input_script_clear(void);
/* Replaces the script. Returns the entry count, or -1 with a message in err (script left empty). */
int      wii_input_script_parse(const char* text, char* err, size_t errlen);
int      wii_input_script_count(void);
/* The script's frame 0 (default 0; parse and clear reset it): launcher --press-at, frames counted from an event in the game. */
void     wii_input_script_origin(uint64_t frame);
/* WPAD_BUTTON_* bits (and WII_INPUT_SHAKE) held at this retrace. */
uint32_t wii_input_script_buttons(uint64_t frame);
#define WII_INPUT_SHAKE 0x10000u            /* not a WPAD bit (outside WPAD_CORE_BUTTON_MASK) */
#define WII_INPUT_TILT_R 0x20000u
#define WII_INPUT_TILT_L 0x40000u
/* How far the sideways remote is tipped: the share of gravity along its long axis, -1..1, + = its right end is lower. The poll thread sets it from
 * the 3DS's accelerometer (pad_tilt.h); without that the TILT bits of the script (`buttons`: this retrace's). */
void     wii_input_tilt_set(float share);
float    wii_input_tilt(uint32_t buttons);

/* Live buttons (3DS pad, main.c): a poll thread calls wii_input_live_set with the bits held right now (WPAD_BUTTON_*,
 * WII_INPUT_SHAKE); the retrace HLE takes them. The first press after wii_input_live_enable turns the script off for
 * the rest of the run. Every press is reported by at least one take, even if released before it. */
void     wii_input_live_enable(int on);     /* off (default): presses are ignored */
void     wii_input_live_set(uint32_t held);
int      wii_input_live_active(void);       /* a press has happened: live buttons replace the script */
uint32_t wii_input_live_take(void);         /* held now | pressed since the last take */
/* What the remote does at this retrace: live buttons once active, else the script. *live = which one. */
uint32_t wii_input_buttons(uint64_t frame, int* live);

#ifdef __cplusplus
}
#endif
#endif
