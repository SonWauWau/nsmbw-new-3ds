/*
 * wii_dvd.h - disc HLE: serves DVD reads from the extracted data partition in private_disc/
 * (made by disc_import.py from wauwau's own dump; personal data, never archived or shared).
 *
 * Level: the SDK's DVDReadAbsAsyncPrio (hooked in nsmbw_hle.cpp) passes a disc offset in 4-byte
 * words. Every recompiled DVD file-system function above it (DVDConvertPathToEntrynum, DVDFastOpen,
 * DVDOpen, DVDReadPrio, DVDReadAsyncPrio) runs unchanged on the FST, which wii_dvd_install() puts
 * into guest memory the way the apploader leaves it (0x80000038 = FST, 0x8000003C = its size).
 *
 * Disc map (all byte offsets inside the data partition):
 *   sys/boot.bin @0 (0x440), sys/bi2.bin @0x440 (0x2000), sys/apploader.img @0x2440,
 *   sys/main.dol @ boot.bin[0x420]*4, sys/fst.bin @ boot.bin[0x424]*4, every FST file @ its offset*4.
 * A read must start inside one of these and end at most 31 bytes past its end (the SDK's DVDRead
 * allows offset + length < fileLength + 32). Bytes past the end of a host file read as zero: an
 * APPROXIMATION, on the disc they are whatever follows (usually padding).
 * Anything else (offset in no file, longer read, unreadable host file) is an error, never faked.
 */
#ifndef WII_DVD_H
#define WII_DVD_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Loads <dir>/sys/boot.bin + fst.bin, checks the boot.bin game ID against game_id (6 chars, may be
 * NULL), the FST size against boot.bin, and that every FST file exists under <dir>/files with its
 * exact size. Returns 1, or 0 with the reason in wii_dvd_error(). */
int  wii_dvd_open(const char* dir, const char* game_id);
void wii_dvd_close(void);
/* 1 (set before wii_dvd_open): FST files are not checked at open; each one is checked (exists, exact FST size)
 * the first time it is read, with the same messages, as a failed read. Measured 2026-12-12 in Azahar: one stat()
 * on the SD = 33 ms, 1184 files = 39.8 s before the game started. 0 (default): all checked at open. */
extern int wii_dvd_defer_file_checks;
const char* wii_dvd_error(void);

uint32_t wii_dvd_file_count(void);     /* FST file entries (directories not counted) */
uint32_t wii_dvd_fst_size(void);       /* bytes */

/* Writes what the apploader leaves for the game, after wii_boot_lowmem(): the FST copied to
 * (BootInfo arenaHi 0x80000034 - size) & ~31, then 0x80000034 = 0x80000038 = that address,
 * 0x8000003C = size rounded up to 32, disc number/version (0x80000006/7) from boot.bin.
 * GUESS from memory of the GameCube apploader (arena hi lowered to the FST): not verified against a
 * Wii dump. On SMNE01 OSInit (sub_801AA800) takes MEM1 arena hi from 0x80003110 (wii_boot.c:
 * 0x8179D500), which stays below the FST. Returns the FST guest address, 0 on error. */
uint32_t wii_dvd_install(void);

/* Copies len bytes from disc byte offset off into guest memory at addr (RAM only).
 * Returns 1, or 0 with the reason in wii_dvd_error(). */
int  wii_dvd_read(uint64_t off, uint32_t addr, uint32_t len);

/* Disc path of the file holding byte offset off ("files/rels/x.rel.LZ", "sys/fst.bin"), or NULL. */
const char* wii_dvd_path_at(uint64_t off);

unsigned long long wii_dvd_reads(void);          /* successful reads so far */
unsigned long long wii_dvd_bytes(void);          /* bytes copied so far */
/* host files opened and the time that took, in units of wii_dvd_clock (NULL: not measured) */
extern uint64_t (*wii_dvd_clock)(void);
unsigned long long wii_dvd_opens(void);
unsigned long long wii_dvd_open_ticks(void);

/* Set by the launcher: the DVD hooks report a failed read or an unimplemented DVD command here (exit 14). */
extern void (*wii_dvd_fatal_hook)(const char* why);

#ifdef __cplusplus
}
#endif
#endif
