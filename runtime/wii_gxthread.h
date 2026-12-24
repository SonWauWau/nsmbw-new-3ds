/*
 * wii_gxthread.h - the GX front-end on its own thread (New 3DS core 2; host: a pthread), fed while the game writes.
 *
 * Why it is safe (evidence: wii_launcher --gx-hazard, 3600-retrace run, HANDOFF 2026-12-13): the Wii GPU consumes
 * the FIFO while the CPU keeps running, and the game waits for it only in GXDrawDone (at ~16-19% of the NEXT frame:
 * EGG waits there for the previous frame's GPU work). Hashing every guest RAM range wii_gx reads (textures, TLUTs,
 * vertex arrays, XF indexed loads, display lists) at the game's GXDrawDone: 0 of 3597 frames changed any of them
 * before it. So: GX runs on this thread as the stream arrives; the game's GXDrawDone waits (wii_gxthread_sync)
 * until every byte sent before it is processed - the same rule the hardware gives the game.
 *
 * Producer (the game's thread, through the WG-pipe sink): put32() per 32-byte burst into a ring, publish() makes
 * the bytes visible to the consumer (every WII_GXTHREAD_PUBLISH bytes and at sync), sync() = publish + wait until
 * all of it is consumed. A full ring makes the producer wait (bounded lag, like the real FIFO's high watermark).
 * Consumer (the thread): calls consume(data, len) with every published byte, in order, in contiguous pieces (a
 * piece ends at the ring end; wii_gx_run keeps an incomplete command for the next call).
 * One producer thread, one consumer thread. Everything shared is under one lock except the ring bytes, which
 * the lock's release/acquire orders (written before publish, read after the consumer took the published index).
 */
#ifndef WII_GXTHREAD_H
#define WII_GXTHREAD_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WII_GXTHREAD_PUBLISH 4096u     /* producer publishes at least this often (bytes) */

typedef void (*WiiGxThreadConsumeFn)(const uint8_t* data, size_t len);

typedef struct WiiGxThreadStats {
    uint64_t bytes;            /* bytes put */
    uint64_t publishes;        /* publish() that made new bytes visible */
    uint64_t wakeups;          /* publishes that had to wake a waiting consumer */
    uint64_t syncs;            /* sync() calls */
    uint64_t sync_waits;       /* syncs that had to wait for the consumer */
    uint64_t sync_ticks;       /* time the producer waited in sync / wait (wii_gxthread_clock units) */
    uint64_t full_waits;       /* puts that waited for ring space */
    uint64_t full_ticks;
    uint64_t busy_ticks;       /* time the consumer spent in consume() */
    uint64_t pieces;           /* consume() calls */
    /* the frame between two GXDrawDones that had stream before them (the game's frame), summed; its parts in order: */
    uint64_t fr_n;             /* frames */
    uint64_t fr_begin;         /* picture copy, waiting for the retrace, up to the last sync without new stream */
    uint64_t fr_lead;          /* until the first stream bytes are published: the GX thread has nothing to do */
    uint64_t fr_body;          /* until the game calls GXDrawDone */
    uint64_t fr_wait;          /* until the GX thread has caught up (interrupts delivered meanwhile included) */
    uint64_t fr_starved;       /* of body + wait: the GX thread had nothing to do (busy time taken off) */
} WiiGxThreadStats;

/* Starts the thread. ring_bytes: a multiple of 32. core: 3DS processor id (2 = New 3DS core 2), ignored on the
 * host. Returns 0, or -1 (no memory / thread not created: the caller stays serial). */
int  wii_gxthread_start(size_t ring_bytes, WiiGxThreadConsumeFn consume, int core);
int  wii_gxthread_running(void);
/* 1 if the caller IS the consumer thread (it must not stop / join itself, e.g. a fatal error inside the GX code) */
int  wii_gxthread_is_current(void);
void wii_gxthread_put32(const uint8_t* burst);     /* producer: one 32-byte burst */
/* producer, without the copy: room for *room bytes (a multiple of 32, at most WII_GXTHREAD_PUBLISH) at the ring's write
 * position, waiting while the ring is too full; commit(n) = the first n of them (a multiple of 32) are written. */
uint8_t* wii_gxthread_reserve(unsigned* room);
void wii_gxthread_commit(unsigned n);
void wii_gxthread_publish(void);                   /* producer */
void wii_gxthread_sync(void);                      /* producer: publish, then wait until all is consumed */
/* sync in two parts, so that the producer can do something else meanwhile (GXDrawDone: the idle loop delivers interrupts,
 * as on the console): send = publish, returns the place in the stream; wait = 1 once everything up to it is consumed, after at
 * most ns (0: only look, UINT64_MAX: as long as it takes). */
uint32_t wii_gxthread_send(void);
int  wii_gxthread_wait(uint32_t mark, uint64_t ns);
void wii_gxthread_stop(void);                      /* producer: sync, end and join the thread */
const WiiGxThreadStats* wii_gxthread_stats(void);  /* read without the lock: counters may be slightly torn */
extern uint64_t (*wii_gxthread_clock)(void);       /* for the wait / busy times; NULL: not timed */

/* where the ring comes from (default malloc / free; the 3DS launcher points them at the linear heap) */
extern void* (*wii_gxthread_alloc)(size_t);
extern void (*wii_gxthread_free)(void*);
#ifdef __cplusplus
}
#endif
#endif
