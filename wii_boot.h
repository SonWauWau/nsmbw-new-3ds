/*
 * wii_boot.h - what the disc apploader / IOS leave in memory before a game's __start runs.
 *
 * The values follow Dolphin's HLE boot (Boot_BS2Emu.cpp, SetupWiiMemory), written down from
 * memory of that file: NOT yet checked against a real memory dump. Compare them against a
 * Dolphin dump of 0x80000000..0x80003200 taken at the entry point before trusting them.
 *
 * Deliberate difference: 0x800000F4 (BI2 / boot arguments pointer) is left 0, so __start skips
 * the argument/debugger path (that path contains a blrl at 0x800040E4 that XenonRecomp turns into
 * a trap).
 */
#ifndef WII_BOOT_H
#define WII_BOOT_H

#include <stddef.h>
#include <stdint.h>
#include "wii_dol.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Clears 0x80000000..0x80003FFF and writes the boot globals. game_id: 6 chars, e.g. "SMNE01".
 * wii_mem must be initialised. */
void wii_boot_lowmem(const char* game_id);

/* Reads a whole file. Returns a malloc'd buffer (free it) or NULL; *size receives the length. */
uint8_t* wii_boot_read_file(const char* path, size_t* size);

/* Reads, parses and loads a DOL into guest memory. On success the file buffer is freed. */
WiiDolError wii_boot_load_dol(const char* path, WiiDol* out);

#ifdef __cplusplus
}
#endif
#endif
