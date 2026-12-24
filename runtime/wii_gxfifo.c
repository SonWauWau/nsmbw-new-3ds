/* wii_gxfifo.c - GX write-gather pipe sink (see wii_gxfifo.h). */
#include "wii_gxfifo.h"
#include "wii_mem.h"
#include "wii_wgpipe.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

WiiGxStreamFn wii_gxfifo_stream_consumer;
WiiGxListFn   wii_gxfifo_list_consumer;
void (*wii_gxfifo_stream_sink)(const uint8_t* burst);
void (*wii_gxfifo_frame_hook)(void);
uint8_t* (*wii_gxfifo_ring_reserve)(unsigned* room);
void (*wii_gxfifo_ring_commit)(unsigned bytes);
void (*wii_gxfifo_fatal_hook)(const char* why);

static struct {
    unsigned long long fast_bytes0;         /* wii_wg_fast_bytes at init (stats count from there) */
    uint32_t pi_base, pi_end, pi_wptr;      /* as written; pi_wptr carries the wrap bit */
    uint16_t cp_base_lo, cp_base_hi;
    int      configured;                    /* a write pointer was set */
    int      session;                       /* FIFO set by the last write-pointer store, not yet closed */
    uint32_t session_base;
    uint8_t* stream;  size_t stream_n, stream_cap;
    uint8_t* lists;   size_t lists_n, lists_cap;
    uint8_t* direct;                        /* direct mode: first byte of the ring room not yet committed (NULL: off) */
    WiiGxFifoStats st;
} g;

static void fatal(const char* fmt, uint32_t a, uint32_t b)
{
    char why[200];
    snprintf(why, sizeof why, fmt, a, b);
    if (wii_gxfifo_fatal_hook) wii_gxfifo_fatal_hook(why);
}

static void burst(void);
static int direct_store(unsigned size, uint64_t value);

void wii_gxfifo_free(void)
{
    free(g.stream);
    free(g.lists);
    memset(&g, 0, sizeof g);
    wii_wg_n = 0;
    wii_wg_p = wii_wg_lim = NULL;
}

void wii_gxfifo_init(size_t stream_capacity, size_t list_capacity)
{
    wii_gxfifo_free();
    g.stream = (uint8_t*)malloc(stream_capacity ? stream_capacity : 1);
    g.lists = (uint8_t*)malloc(list_capacity ? list_capacity : 1);
    g.stream_cap = g.stream ? stream_capacity : 0;
    g.lists_cap = g.lists ? list_capacity : 0;
    g.fast_bytes0 = wii_wg_fast_bytes;
    wii_wg_direct = direct_store;
    wii_wg_full = burst;                    /* wii_wgpipe.h fast path: same buffer, same burst */
}

int wii_gxfifo_immediate(void)
{
    const uint32_t cp = ((uint32_t)g.cp_base_hi << 16 | g.cp_base_lo) & 0x3FFFFFFFu;
    return g.configured && cp != 0 && cp == (g.pi_base & 0x3FFFFFFFu);
}

static uint32_t wptr_addr(void) { return g.pi_wptr & WII_GX_WPTR_MASK; }

static void put_be32(uint8_t* p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = (uint8_t)v; }

/* Queues [base, wptr) of the FIFO being left, if it was not the GP FIFO and something was written. */
static void close_list(void)
{
    if (!g.session) return;
    g.session = 0;
    if (wii_gxfifo_immediate() || (g.pi_wptr & WII_GX_WRAP_BIT)) return;
    const uint32_t base = g.session_base & WII_GX_WPTR_MASK, wp = wptr_addr();
    if (wp <= base) return;
    const uint32_t len = wp - base;
    const uint8_t* src = wii_translate(0x80000000u | base, len);
    if (!src) { fatal("GX FIFO: display list 0x%08X+0x%X is not in guest RAM", base, len); return; }
    if (g.lists_cap - g.lists_n < (size_t)len + 8) {
        fatal("GX FIFO: display-list queue full (%u bytes queued, record of %u bytes): nothing drained it", (uint32_t)g.lists_n, len);
        return;
    }
    put_be32(g.lists + g.lists_n, 0x80000000u | base);
    put_be32(g.lists + g.lists_n + 4, len);
    memcpy(g.lists + g.lists_n + 8, src, len);
    g.lists_n += 8 + (size_t)len;
    g.st.list_records++;
    g.st.list_bytes += len;
}

/* ---- direct mode (wii_gxfifo.h): the bytes from g.direct to wii_wg_p are in the ring's room, not handed over yet */
static void direct_commit(void)
{
    const uint32_t whole = (uint32_t)(wii_wg_p - g.direct) & ~(WII_GX_BURST - 1);
    if (!whole) return;
    g.direct += whole;
    wii_gxfifo_ring_commit(whole);
    g.st.bursts += whole / WII_GX_BURST;
    g.st.stream_bytes += whole;
    g.st.wg_bytes += whole;
    /* the PI write pointer as burst() moves it */
    const uint32_t end = g.pi_end & 0x3FFFFFFFu;
    uint32_t wp = wptr_addr(), wrap = g.pi_wptr & WII_GX_WRAP_BIT;
    for (uint32_t left = whole; left;) {
        uint32_t n = end > wp ? (end - wp + WII_GX_BURST - 1) & ~(WII_GX_BURST - 1) : WII_GX_BURST;
        if (n > left) n = left;
        wp += n; left -= n;
        if (wp >= end) { wp = g.pi_base & WII_GX_WPTR_MASK; wrap = WII_GX_WRAP_BIT; g.st.wraps++; }
    }
    g.pi_wptr = wp | wrap;
}
static void direct_room(void)
{
    unsigned n = 0;
    g.direct = wii_wg_p = wii_gxfifo_ring_reserve(&n);
    wii_wg_lim = wii_wg_p + n;
}
static int direct_store(unsigned size, uint64_t value)       /* a store the room has no place for (or direct mode is off) */
{
    if (!g.direct) {
        if (wii_wg_n || !wii_gxfifo_ring_reserve || !wii_gxfifo_ring_commit || !wii_gxfifo_immediate() || !(g.pi_base & 0x3FFFFFFFu) || !(g.pi_end & 0x3FFFFFFFu)) return 0;
        direct_room();
    }
    for (unsigned i = 0; i < size; i++) {
        if (wii_wg_p == wii_wg_lim) { direct_commit(); direct_room(); }   /* the room is whole bursts: nothing is left over */
        *wii_wg_p++ = (uint8_t)(value >> (8 * (size - 1 - i)));
    }
    return 1;
}
static void direct_leave(void)                               /* back to the gather buffer; it gets the bytes of the open burst */
{
    if (!g.direct) return;
    direct_commit();
    wii_wg_n = (unsigned)(wii_wg_p - g.direct);
    memcpy(wii_wg_pipe, g.direct, wii_wg_n);
    g.st.wg_bytes += wii_wg_n;
    g.direct = wii_wg_p = wii_wg_lim = NULL;
}
void wii_gxfifo_flush(void) { if (g.direct) direct_commit(); }

/* A PI FIFO register is about to change: the gather pipe must hold only GXFlush's zero padding. */
static int reconfigure(void)
{
    direct_leave();
    for (unsigned i = 0; i < wii_wg_n; i++)
        if (wii_wg_pipe[i]) {
            fatal("GX FIFO: CPU FIFO reprogrammed with %u non-zero byte(s) still in the write-gather pipe (would be lost; first at %u)", wii_wg_n, i);
            return 0;
        }
    g.st.pad_dropped += wii_wg_n;
    wii_wg_n = 0;
    close_list();
    return 1;
}

static void burst(void)
{
    if (!g.configured || !(g.pi_base & 0x3FFFFFFFu) || !(g.pi_end & 0x3FFFFFFFu)) {
        fatal("GX FIFO: 32-byte burst with no CPU FIFO configured (PI base 0x%08X, end 0x%08X)", g.pi_base, g.pi_end);
        return;
    }
    const uint32_t wp = wptr_addr();
    const int imm = wii_gxfifo_immediate();
    if (imm && !wii_gxfifo_stream_sink && g.stream_cap - g.stream_n < WII_GX_BURST) {
        fatal("GX FIFO: host command stream full (%u of %u bytes): nothing drained it", (uint32_t)g.stream_n, (uint32_t)g.stream_cap);
        return;
    }
    uint8_t* dst = wii_translate(0x80000000u | wp, WII_GX_BURST);
    if (!dst) { fatal("GX FIFO: write pointer 0x%08X (+32) is not in guest RAM (base 0x%08X)", wp, g.pi_base); return; }
    memcpy(dst, wii_wg_pipe, WII_GX_BURST);
    if (imm && wii_gxfifo_stream_sink) {
        wii_gxfifo_stream_sink(wii_wg_pipe);              /* the GX thread's ring (wii_gxthread) */
        g.st.stream_bytes += WII_GX_BURST;
    } else if (imm) {
        memcpy(g.stream + g.stream_n, wii_wg_pipe, WII_GX_BURST);
        g.stream_n += WII_GX_BURST;
        if (g.stream_n > g.st.stream_peak) g.st.stream_peak = g.stream_n;
        g.st.stream_bytes += WII_GX_BURST;
    }
    g.st.bursts++;
    wii_wg_n = 0;
    uint32_t next = wp + WII_GX_BURST;
    uint32_t wrap = g.pi_wptr & WII_GX_WRAP_BIT;
    if (next >= (g.pi_end & 0x3FFFFFFFu)) {
        if (!imm) {
            fatal("GX FIFO: display list / CPU FIFO overflow: write pointer reached end 0x%08X (base 0x%08X); the hardware would overwrite the list start",
                  g.pi_end, g.pi_base);
            /* wrap state is still recorded so __GXSaveCPUFifo would see it */
        } else g.st.wraps++;
        next = g.pi_base & WII_GX_WPTR_MASK;
        wrap = WII_GX_WRAP_BIT;
    }
    g.pi_wptr = next | wrap;
}

int wii_gxfifo_store(uint32_t addr, unsigned size, uint64_t value)
{
    if ((addr & ~(WII_GX_BURST - 1)) == WII_GX_WGPIPE) {          /* whole 32-byte line: psq_st writes ps1 at +4 */
        if (size != 1 && size != 2 && size != 4 && size != 8) { fatal("GX FIFO: WG pipe store of %u bytes", size, 0); return 1; }
        if (g.direct) return direct_store(size, value);
        g.st.wg_bytes += size;
        if (wii_wg_n + size <= WII_GX_BURST) {                     /* fits in the line (the usual case): no byte loop */
            uint8_t* p = wii_wg_pipe + wii_wg_n;
            switch (size) {
            case 8: p[0] = (uint8_t)(value >> 56); p[1] = (uint8_t)(value >> 48); p[2] = (uint8_t)(value >> 40);
                    p[3] = (uint8_t)(value >> 32); p += 4; /* fall through */
            case 4: p[0] = (uint8_t)(value >> 24); p[1] = (uint8_t)(value >> 16); p += 2; /* fall through */
            case 2: p[0] = (uint8_t)(value >> 8); p += 1; /* fall through */
            default: p[0] = (uint8_t)value;
            }
            wii_wg_n += size;
            if (wii_wg_n == WII_GX_BURST) burst();
            return 1;
        }
        for (unsigned i = 0; i < size; i++) {
            if (wii_wg_n == WII_GX_BURST) { burst(); if (wii_wg_n == WII_GX_BURST) return 1; }   /* still blocked after a fatal */
            wii_wg_pipe[wii_wg_n++] = (uint8_t)(value >> (8 * (size - 1 - i)));
            if (wii_wg_n == WII_GX_BURST) burst();
        }
        return 1;
    }
    if (size == 4 && (addr == WII_GX_PI_BASE || addr == WII_GX_PI_END || addr == WII_GX_PI_WPTR)) {
        if (!reconfigure()) return 1;
        const uint32_t v = (uint32_t)value;
        if (addr == WII_GX_PI_BASE) g.pi_base = v;
        else if (addr == WII_GX_PI_END) g.pi_end = v;
        else { g.pi_wptr = v & (WII_GX_WPTR_MASK | WII_GX_WRAP_BIT); g.configured = 1; g.session = 1; g.session_base = g.pi_base; }
        return 1;
    }
    if (size == 2 && (addr == WII_GX_CP_BASE_LO || addr == WII_GX_CP_BASE_HI)) {
        direct_leave();                                       /* may stop being the GP FIFO */
        if (addr == WII_GX_CP_BASE_LO) g.cp_base_lo = (uint16_t)value; else g.cp_base_hi = (uint16_t)value;
        return 0;   /* only observed: the launcher keeps treating CP registers as unmodelled */
    }
    return 0;
}

int wii_gxfifo_load(uint32_t addr, unsigned size, uint64_t* out)
{
    if (size != 4) return 0;
    if (addr == WII_GX_PI_BASE) { *out = g.pi_base; return 1; }
    if (addr == WII_GX_PI_END) { *out = g.pi_end; return 1; }
    if (addr == WII_GX_PI_WPTR) { wii_gxfifo_flush(); *out = g.pi_wptr; return 1; }
    return 0;
}

void wii_gxfifo_end_frame(void)
{
    wii_gxfifo_flush();
    if (wii_gxfifo_stream_sink && wii_gxfifo_frame_hook) wii_gxfifo_frame_hook();
    if (wii_gxfifo_stream_consumer && g.stream_n) {
        wii_gxfifo_stream_consumer(g.st.frames, g.stream, g.stream_n);
        g.stream_n = 0;
    }
    if (wii_gxfifo_list_consumer && g.lists_n) {
        for (size_t o = 0; o < g.lists_n;) {
            const uint8_t* r = g.lists + o;
            const uint32_t a = (uint32_t)r[0] << 24 | r[1] << 16 | r[2] << 8 | r[3];
            const uint32_t n = (uint32_t)r[4] << 24 | r[5] << 16 | r[6] << 8 | r[7];
            wii_gxfifo_list_consumer(g.st.frames, a, r + 8, n);
            o += 8 + (size_t)n;
        }
        g.lists_n = 0;
    }
    g.st.frames++;
}

const WiiGxFifoStats* wii_gxfifo_stats(void)
{
    static WiiGxFifoStats out;
    out = g.st;
    if (g.direct) out.wg_bytes += (uint64_t)(wii_wg_p - g.direct);
    out.wg_bytes += wii_wg_fast_bytes - g.fast_bytes0;   /* stores the wii_wgpipe.h fast path took */
    return &out;
}
size_t   wii_gxfifo_stream_pending(void) { return g.stream_n; }
unsigned wii_gxfifo_pipe_pending(void) { return g.direct ? (unsigned)(wii_wg_p - g.direct) & (WII_GX_BURST - 1) : wii_wg_n; }
