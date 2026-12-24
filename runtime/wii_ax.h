/*
 * wii_ax.h - stand-in for the AX DSP ucode at the command-list level: what the DSP does for one AX frame (3 ms, 96
 * samples at 32 kHz): advances, decodes, resamples and mixes the voices of the parameter block (PB) list, exchanges
 * the AUX buses with the game, limits, and writes the stereo block the AI plays. No DSP code runs.
 *
 * Evidence. From the game's own code and data (SMNE01, 2026-12-20):
 *  - command list: __AXOutNewFrame -> 801A0E90 writes 00 SETUP(u32) 01 ADD_TO_LR(u32) 04 PROCESS(u32 first PB)
 *    05/06/07 MIX_AUX A/B/C(u16 volume, u32 send, u32 return) 0A COMPRESSOR(u16 threshold, u16 release frames,
 *    u32 table) 0D WM_OUTPUT(4 x u32) 0B OUTPUT(u16 volume, u32 surround, u32 LR) 0E END.
 *  - PB (0x140 bytes) offsets: __AXSyncPBs 801A25C0 copies the fields group by group. The 12 volume/delta pairs at
 *    +0x14 and the mixer control bits at +0x0C: NW4R's SetMix 80264400 (which pair sets which bit) and the cycle
 *    estimate in 801A2B10 (5 bits per bus group at bit 0, 16, 21, 26).
 *  - depop: 801A2450 adds the PB's 12 last-mixed values (+0x52) per bus when a voice is cut; 801A2190 turns the sum
 *    into (start value, -1/96 step) pairs = the SETUP block, in the order L R S, AUXA L R S, AUXB, AUXC.
 *  - compressor table 0x8032E440: 11 attack + 10 release ramps of 96 u16 (0x8000 = 1.0).
 *  - low-pass: AXGetLpfCoefs 801A3290 makes a0 = 0x7FFF - b0, so y = a0*x + b0*y_prev.
 * From memory of Dolphin's AXWii HLE, not from the game: opcode meanings, ADPCM/PCM decoding, the linear resampler
 * (the DSP's 4-tap filter table is in its ROM, which we do not have: linear is used for it too), biquad scaling,
 * the order right, left in the AI block.
 * Until 2026-12-20 +0x40..+0x44 was read as "parameter update counts" (old ucode layout). Here it is the last
 * volume pair and the time delay switch: this ucode has no update list.
 * NOT modelled: remote speaker output (0D is skipped), the initial time delay (+0x44, counted in stats.itd).
 */
#ifndef WII_AX_H
#define WII_AX_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    AXPB_NEXT = 0x00, AXPB_THIS = 0x04, AXPB_SRC_TYPE = 0x08, AXPB_MIXER_CONTROL = 0x0C, AXPB_RUNNING = 0x10,
    AXPB_IS_STREAM = 0x12, AXPB_MIXER = 0x14, AXPB_ITD = 0x44, AXPB_DPOP = 0x52,
    AXPB_VOL = 0x6A, AXPB_VOL_DELTA = 0x6C, AXPB_LOOPING = 0x6E, AXPB_FORMAT = 0x70, AXPB_LOOP_ADDR = 0x72,
    AXPB_END_ADDR = 0x76, AXPB_CUR_ADDR = 0x7A, AXPB_COEFS = 0x7E, AXPB_GAIN = 0x9E, AXPB_PRED_SCALE = 0xA0,
    AXPB_YN1 = 0xA2, AXPB_YN2 = 0xA4, AXPB_RATIO = 0xA6, AXPB_FRAC = 0xAA, AXPB_LAST_SAMPLES = 0xAC,
    AXPB_LOOP_PRED_SCALE = 0xB4, AXPB_LOOP_YN1 = 0xB6, AXPB_LOOP_YN2 = 0xB8,
    AXPB_LPF = 0xBA,                    /* on, yn1, a0, b0 */
    AXPB_BIQUAD = 0xC2,                 /* on, xn1, xn2, yn1, yn2, b0, b1, b2, a1, a2 */
    AXPB_SIZE = 0x140
};
enum { AX_FMT_ADPCM = 0x00, AX_FMT_PCM16 = 0x0A, AX_FMT_PCM8 = 0x19 };
enum { AX_SRC_4TAP = 0, AX_SRC_LINEAR = 1, AX_SRC_NONE = 2 };
/* the PB's 12 mixer pairs and depop values, in PB order */
enum { AX_L, AX_R, AX_AL, AX_AR, AX_BL, AX_BR, AX_CL, AX_CR, AX_S, AX_AS, AX_BS, AX_CS, AX_BUSES };
#define WII_AX_SAMPLES 96               /* per AX frame: 3 ms at 32 kHz */
#define WII_AX_RATE 32000
#define WII_AX_MAX_PBS 256              /* a longer (or cyclic) PB list is refused */

typedef struct WiiAxStats {
    uint64_t lists, pbs, voice_frames, voices_ended, loops;
    uint64_t mixed;                     /* voice x bus additions done */
    uint64_t src4tap, lpf, biquad, itd; /* voice frames that asked for these */
    uint64_t limited, clipped;          /* frames the compressor acted on; output samples cut at 16 bit */
    uint32_t peak;                      /* largest |output sample| so far */
} WiiAxStats;
extern WiiAxStats wii_ax_stats;

/* Receives every output block: n stereo samples, left first, host order. Called inside wii_ax_process_list. */
extern void (*wii_ax_sink)(const int16_t* lr, unsigned n);
/* 1 (default): decode and mix. 0: voices only advance (no sound wanted): addresses and states stay the same. */
extern int wii_ax_mix_on;

void wii_ax_reset(void);                /* compressor and volume ramps back to the start state */

/* Processes one command list (what the DSP would do for one AX frame). 0 = ok, -1 = a command, PB or sample
 * address it does not model (message in err; guest memory may be partly updated). */
int wii_ax_process_list(uint32_t addr, uint32_t size, char* err, size_t errlen);

/* One PB for n <= WII_AX_SAMPLES output samples into the buses (used by the list walk, exposed for tests). */
int wii_ax_run_voice(uint32_t pb, unsigned n, char* err, size_t errlen);
extern int32_t wii_ax_bus[AX_BUSES][WII_AX_SAMPLES];

#ifdef __cplusplus
}
#endif
#endif
