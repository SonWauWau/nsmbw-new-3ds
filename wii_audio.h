/*
 * wii_audio.h - the way from the AX mixer (wii_ax.c, 32 kHz stereo, 96 samples per AX frame) to a sound device.
 * One ring buffer, one writer (the thread that mixes) and one reader (the device's thread), no locks.
 *   writer: wii_audio_push = the wii_ax_sink. A full ring drops the new block (counted), the game never waits.
 *   reader: wii_audio_pull. It starts (and restarts after running dry) only when the ring holds prebuffer samples, so
 *           a short gap does not turn into a burst of clicks; around a gap the signal fades over 64 samples.
 * Host: wii_audio_wav_* writes everything pushed to a WAV file (the launcher's --wav). It is sound of the owner's own
 * game: private like a RAM dump.
 */
#ifndef WII_AUDIO_H
#define WII_AUDIO_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WII_AUDIO_RING 16384u           /* stereo samples (0.51 s at 32 kHz), power of two */
typedef struct WiiAudioStats {
    uint64_t pushed, pulled, dropped;   /* stereo samples */
    uint64_t silence;                   /* samples handed out as silence after the first sound */
    uint32_t gaps;                      /* times the ring ran dry */
    uint32_t fill_min, fill_max;        /* ring fill seen by the reader since wii_audio_stats_mark */
} WiiAudioStats;
extern WiiAudioStats wii_audio_stats;
extern unsigned wii_audio_prebuffer;    /* stereo samples to collect before playing (default 2048 = 64 ms; at most the reserve) */

void wii_audio_reset(void);
void wii_audio_push(const int16_t* lr, unsigned n);
/* Always fills n stereo samples (silence where there is no sound); returns how many came from the game. */
unsigned wii_audio_pull(int16_t* lr, unsigned n);
unsigned wii_audio_fill(void);

/* Demand clock (real-time output). The game mixes one AX frame (3 ms) per AI interrupt, and interrupts are only
 * delivered while it idles, i.e. between two game frames. A clock would lose the ticks of a slow frame (Azahar, CIA 32:
 * 5167 of 74000 ticks: music at 1/14 of its tempo); so the ring asks for blocks instead. Called whenever the game
 * idles: 2 = fill below what the longest recent stretch without a call needs (deliver before anything else), 1 = room
 * for more, 0 = full, *later_ns = when to ask again. The reserve follows the game: about 1.15 x the longest recent
 * stretch + 16 ms; stretches over 400 ms (loading) are not bridged, there the sound pauses.
 * If nobody reads the ring (device gone), it falls back to one block per 3 ms, so the game never waits for sound. */
int wii_audio_want(uint64_t now_ns, uint64_t* later_ns);
extern unsigned wii_audio_reserve;      /* current reserve in stereo samples (log) */
void wii_audio_stats_mark(void);        /* restart fill_min / fill_max */

int  wii_audio_wav_open(const char* path, unsigned rate);  /* 0 ok */
void wii_audio_wav_close(void);

#ifdef __cplusplus
}
#endif
#endif
