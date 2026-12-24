/*
 * wii_logfile.h - a log file whose writing never holds up the program (3DS launcher: log.txt on the SD card).
 *
 * Hardware run 8 (2026-12-22, CIA 38): the 2DS stood still six times for 4.4 - 7.0 s, each time exactly when log.txt grew over a
 * multiple of 32 KB = a new cluster of the card (FAT32, 125 GB, 84 % full: the console looks for a free cluster through the whole
 * allocation table), and the text was written by the game's own thread. So:
 *  - the file has its whole size from the start and is overwritten in place: nothing is allocated while the game runs;
 *  - a thread of its own writes it; the program only copies its text into a ring in memory.
 * Layout: the first `head` bytes keep the start of the run, the rest is written round and round. After the first round the
 * newest text is followed by the line WII_LOGFILE_MARK and then by the oldest text still there (tools/log_unwrap.py puts it in
 * order). What was never written is line feeds.
 */
#ifndef WII_LOGFILE_H
#define WII_LOGFILE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WII_LOGFILE_MARK "\n=== the newest line is above, the oldest that is left below ===\n"
#define WII_LOGFILE_MOST (1024u * 1024u)     /* a longer file is cut */

/* Where the next bytes go (pure, test_wii_logfile.c) */
typedef struct WiiLogPlace { uint32_t size, head, pos; unsigned rounds; } WiiLogPlace;
/* of `want` bytes the first *n go to the returned offset */
uint32_t wii_logplace_next(WiiLogPlace* p, uint32_t want, uint32_t* n);

typedef struct WiiLogfileStats {
    uint64_t bytes, lost;          /* text taken / thrown away (the ring was full for too long) */
    unsigned writes, waits;        /* writes to the file; times a put had to wait for room */
    unsigned rounds;               /* times the end of the file was reached */
    uint32_t size, grown;          /* the file; bytes it had to grow at the start */
    double open_ms, sum_ms, max_ms;/* wii_logfile_open; all writes; the longest */
} WiiLogfileStats;

/* Opens path (made `bytes` long if it is shorter, a longer file keeps its size up to WII_LOGFILE_MOST), fills it with line
 * feeds and starts the thread. ring: bytes of text kept in memory. 0 = ok; < 0: nothing was started. core: 3DS. */
int wii_logfile_open(const char* path, uint32_t bytes, uint32_t head, uint32_t ring);
void wii_logfile_put(const char* p, size_t n);          /* any thread */
int wii_logfile_sync(unsigned ms);                      /* waits until everything put so far is in the file; 0 = it is, -1 = time over */
void wii_logfile_close(void);                           /* sync, end the thread, close the file */
const WiiLogfileStats* wii_logfile_stats(void);
extern unsigned wii_logfile_test_ms;                    /* tests: every write takes that much longer */
#ifdef __cplusplus
}
#endif
#endif
