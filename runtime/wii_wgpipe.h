/*
 * wii_wgpipe.h - fast path for stores to the GX write-gather pipe (0xCC008000), 2026-12-14.
 *
 * Host profile of the World 1 map (x86 -O2, --prof-rip): the pipe stores went wii_store_slow -> launcher hook
 * (count, host event record) -> wii_gxfifo_store: ~14% of the guest thread's time without the host-only record().
 * The 3DS map sends ~470k pipe stores/s. With wii_wg_fast set, wii_store_slow appends a 1/2/4/8-byte store that fits
 * in the 32-byte line straight into wii_wg_pipe (the gather buffer wii_gxfifo.c owns) and calls wii_wg_full at 32
 * bytes. Anything else (straddling store, odd size, fast path off) takes the old hook path, which uses the same
 * buffer, so both paths give the same bytes in the same order (test_wii_gxfifo.c 16).
 * Lives in wii_mem.c so the guest store helpers need no call into the launcher.
 */
#ifndef WII_WGPIPE_H
#define WII_WGPIPE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
extern uint8_t  wii_wg_pipe[32];           /* gathered bytes, big-endian order as stored */
extern unsigned wii_wg_n;                  /* bytes in wii_wg_pipe */
extern int      wii_wg_fast;               /* 1: wii_store_slow handles fitting pipe stores itself */
extern void   (*wii_wg_full)(void);        /* wii_wg_n reached 32 (wii_gxfifo.c: the burst) */
/* Direct mode (2026-12-22, GX thread): wii_wg_p .. wii_wg_lim is room in the GX thread's ring; a store that fits goes there and
 * nowhere else (no gather buffer, no copy to the FIFO in guest RAM). Both NULL = off. A store that does not fit calls
 * wii_wg_direct (wii_gxfifo.c): 1 = stored, 0 = not in direct mode, take the gather buffer. */
typedef struct WiiWgRoom { uint8_t *p, *lim; } WiiWgRoom;           /* one object: the ARM code loads both from one address */
extern WiiWgRoom wii_wg_room;
#define wii_wg_p   wii_wg_room.p
#define wii_wg_lim wii_wg_room.lim
extern int    (*wii_wg_direct)(unsigned size, uint64_t value);
extern unsigned long long wii_wg_fast_stores, wii_wg_fast_bytes;   /* counted by the fast path only */
#ifdef __cplusplus
}
#endif
#endif
