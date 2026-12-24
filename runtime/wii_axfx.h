/*
 * wii_axfx.h - native versions of the hottest AX / AXFX library functions (sound cost work, 2026-12-20).
 *
 * Measured in Azahar (CIA 33, title screen): the AI interrupt handler was 23% of the CPU, about half of it the echo
 * effect 801A5C10, which the recompiled code runs sample by sample with a translated load for every word.
 * Each function here does exactly what the game's own function does to guest memory (same wrap-around, same rounding,
 * same order of reads and writes per sample). test_wii_axfx.cpp runs both on random states and compares all of the
 * memory they can reach. Not reproduced: volatile registers and the stack frame, which no caller may read.
 */
#ifndef WII_AXFX_H
#define WII_AXFX_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* 801A5C10: echo over 96 samples x 3 channels. bus = address of 3 buffer pointers (L, R, S), st = the effect's state */
int wii_axfx_delay(uint32_t bus, uint32_t st);      /* 0 = a buffer is not plain RAM, nothing done: run the original */
/* stands in for the reverb 801A3880: no effect, the 3 buffers become silence */
void wii_axfx_reverb_off(uint32_t bus, uint32_t st);
/* 801A2B10: once per AX frame, copies what changed between the game's voices and the DSP's parameter blocks, drops
 * voices over the DSP budget. sda = r13. Includes 801A25C0 (one voice) and 801A2450 (depop sums). */
void wii_ax_sync_voices(uint32_t cycles, uint32_t sda);

#ifdef __cplusplus
}
#endif
#endif
