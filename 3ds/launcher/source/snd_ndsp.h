/*
 * snd_ndsp.h - plays the sound ring (wii_audio.h, 32 kHz stereo) on the 3DS through libctru's ndsp.
 *
 * The sound DSP of a real 3DS needs its firmware component. libctru loads it from SD:/3ds/dspfirm.cdc, a file every
 * owner dumps from his own console (Luma3DS: Rosalina menu, Miscellaneous options, "Dump DSP firmware"); it is not part
 * of this project. Without it there is no sound: snd_start returns SND_NO_FIRM and the game runs silently.
 * Azahar / Citra emulate the DSP at a high level and never look at the component: there (svcGetSystemInfo type 0x20000
 * answers only in the emulator) an empty stand-in is passed if the file is missing.
 */
#ifndef SND_NDSP_H
#define SND_NDSP_H
#include <3ds.h>
enum { SND_OK = 0, SND_NO_FIRM = 1, SND_FAILED = 2 };
int snd_start(void);
void snd_stop(void);                    /* silence and ndspExit; safe to call twice */
int snd_on(void);
int snd_emulator(void);                 /* 1 in Azahar / Citra */
extern Result snd_result;               /* of ndspInit */
extern u32 snd_emu_info[4];             /* emulator query: result, value; Luma3DS query: result, value (log) */
extern volatile u32 snd_blocks;         /* blocks handed to the DSP */
#endif
