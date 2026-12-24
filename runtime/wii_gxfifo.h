/*
 * wii_gxfifo.h - GX write-gather pipe sink. The ONE approved exception to "function-level HLE only"
 * (wauwau, 2026-12-06): GX command writes to 0xCC008000 are inlined everywhere (SDK and game code), so there
 * is no function boundary to hook. Everything around it (GXBeginDisplayList, GXEndDisplayList, GXSetCPUFifo,
 * __GXSaveCPUFifo, GXFlush) stays recompiled and runs unchanged on top of this model.
 *
 * Modelled, and nothing else:
 *   WG pipe   0xCC008000-0xCC00801F (the whole 32-byte line; the offset is ignored: psq_st of a pair writes ps1
 *                         at +4, seen as W32 0xCC008004 from GX code) stores of 1/2/4/8 bytes, appended in program
 *                         order, gathered big-endian into 32-byte bursts. Each full burst is
 *                         written to guest memory at the PI write pointer, which then advances by 32.
 *   PI FIFO   0xCC00300C base, 0xCC003010 end, 0xCC003014 write pointer (stored as written; the write pointer
 *                         reads back with the wrap bit). Evidence: GXSetCPUFifo 801C2E70 writes base & 0x3FFFFFFF,
 *                         top & 0x3FFFFFFF and wrPtr & 0x1FFFFFE0; __GXSaveCPUFifo 801C32E0 reads wrPtr =
 *                         (wptr & 0x1FFFFFE0) + 0x80000000 and wrap = bit 0x20000000. GXEndDisplayList returns
 *                         wrPtr - base, so its size is real (whole bursts: GXFlush pads with 32 zero bytes).
 *   CP FIFO   0xCC000020/22 base lo/hi: stored only, to tell "CPU FIFO is the GP FIFO" (immediate mode) from
 *                         a display list / other FIFO. Written by GXSetGPFifo (801C3050).
 * Wrap rule (from memory of Dolphin, not verified): after a burst, if wptr >= end then wptr = base and the
 * wrap bit is set (sticky until the write pointer is written again).
 *
 * Where bytes go:
 *   immediate mode (PI base == CP base): every burst is also appended to the host command stream, a bounded
 *     buffer drained once per VI retrace (wii_gxfifo_end_frame) into wii_gxfifo_stream_consumer. Wrapping the
 *     ring is normal here.
 *   any other FIFO (display list): memory only. When the PI FIFO is reprogrammed, the bytes written since it
 *     was set ([base, wptr)) are queued as a display-list record for wii_gxfifo_list_consumer.
 * Fails loudly through wii_gxfifo_fatal_hook, never drops: stream or list queue full, a wrap of a non-GP FIFO
 * (display list overflow: the hardware would overwrite the list's start; the SDK itself reports it as a
 * failed list), non-zero bytes still in the pipe when the FIFO is reprogrammed (zero bytes there are GXFlush's
 * NOP padding and are dropped, counted), a burst with no FIFO set or outside guest RAM.
 * After a fatal call the operation is abandoned (the launcher exits there; tests continue).
 */
#ifndef WII_GXFIFO_H
#define WII_GXFIFO_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WII_GX_WGPIPE      0xCC008000u
#define WII_GX_PI_BASE     0xCC00300Cu
#define WII_GX_PI_END      0xCC003010u
#define WII_GX_PI_WPTR     0xCC003014u
#define WII_GX_CP_BASE_LO  0xCC000020u
#define WII_GX_CP_BASE_HI  0xCC000022u
#define WII_GX_WPTR_MASK   0x1FFFFFE0u
#define WII_GX_WRAP_BIT    0x20000000u
#define WII_GX_BURST       32u

typedef struct WiiGxFifoStats {
    uint64_t wg_bytes;          /* bytes stored to the WG pipe */
    uint64_t bursts;            /* 32-byte bursts written to memory */
    uint64_t stream_bytes;      /* bytes appended to the host command stream */
    uint64_t list_records;      /* display-list records queued */
    uint64_t list_bytes;
    uint64_t pad_dropped;       /* zero bytes left in the pipe at a FIFO switch (NOP padding) */
    uint64_t wraps;             /* immediate-mode ring wraps */
    size_t   stream_peak;       /* highest stream occupancy between drains */
    uint32_t frames;            /* wii_gxfifo_end_frame calls */
} WiiGxFifoStats;

/* Clears all state. Capacities in bytes: host command stream and display-list queue (payload + 8 per record). */
void wii_gxfifo_init(size_t stream_capacity, size_t list_capacity);
void wii_gxfifo_free(void);

/* MMIO entry points: return 1 if the address belongs to the sink (value consumed / *out filled), else 0. */
int  wii_gxfifo_store(uint32_t addr, unsigned size, uint64_t value);
int  wii_gxfifo_load(uint32_t addr, unsigned size, uint64_t* out);

/* Drains the stream and the list queue into the consumers (if set) and starts the next frame. Without a
 * consumer the data stays queued (and a full queue is fatal). */
void wii_gxfifo_end_frame(void);

typedef void (*WiiGxStreamFn)(uint32_t frame, const uint8_t* data, size_t len);
typedef void (*WiiGxListFn)(uint32_t frame, uint32_t guest_addr, const uint8_t* data, size_t len);
extern WiiGxStreamFn wii_gxfifo_stream_consumer;
extern WiiGxListFn   wii_gxfifo_list_consumer;
extern void (*wii_gxfifo_fatal_hook)(const char* why);
/* GX thread mode (wii_gxthread.h): set before the first burst. Every immediate-mode burst goes to the sink, in
 * order, instead of the host stream (which then stays empty: the stream consumer gets nothing, the stream-full
 * check does not apply); wii_gxfifo_end_frame calls the frame hook first (publish). Display lists unchanged. */
extern void (*wii_gxfifo_stream_sink)(const uint8_t* burst);
extern void (*wii_gxfifo_frame_hook)(void);
/* Direct mode (wii_wgpipe.h; needs wii_wg_fast): while the CPU FIFO is the GP FIFO, stores go straight into room from
 * ring_reserve (contiguous, *room bytes, a multiple of 32); ring_commit(n) hands over n written bytes (a multiple of 32).
 * The FIFO in guest RAM is NOT written then (only the GPU would read it); the PI write pointer reads back as before.
 * Set both together with wii_gxfifo_stream_sink (used while the pipe holds bytes from before direct mode began). */
extern uint8_t* (*wii_gxfifo_ring_reserve)(unsigned* room);
extern void (*wii_gxfifo_ring_commit)(unsigned bytes);
void wii_gxfifo_flush(void);                  /* whole 32-byte bursts written so far -> ring_commit; before a GX thread sync */

const WiiGxFifoStats* wii_gxfifo_stats(void);
size_t   wii_gxfifo_stream_pending(void);     /* bytes queued, not yet drained */
unsigned wii_gxfifo_pipe_pending(void);       /* bytes in the gather pipe (< 32) */
int      wii_gxfifo_immediate(void);          /* PI FIFO is the GP FIFO */

#ifdef __cplusplus
}
#endif
#endif
