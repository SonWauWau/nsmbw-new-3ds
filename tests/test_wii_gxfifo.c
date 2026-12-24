/* Tests the GX write-gather pipe sink (wii_gxfifo.c). Register sequences follow the game's SDK code
 * (GXSetCPUFifo 801C2E70, __GXSaveCPUFifo 801C32E0, GXFlush 801C4AD0); the wrap rule is from memory of
 * Dolphin. These tests check the model against that reading, not against hardware. One block per behaviour. */
#include "wii_gxfifo.h"
#include "wii_wgpipe.h"
#include "wii_mem.h"
#include <stdio.h>
#include <string.h>

static uint8_t m1[WII_MEM1_MAP_SIZE], m2[64u << 20];
static int checks, failed, fatals;
static char last[256];
static void on_fatal(const char* why) { fatals++; snprintf(last, sizeof last, "%s", why); }
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s (last fatal: %s)\n", __LINE__, #c, last); } } while (0)

/* GXSetCPUFifo: base & 0x3FFFFFFF, top & 0x3FFFFFFF, wrPtr & 0x1FFFFFE0 */
static void set_cpu_fifo(uint32_t base, uint32_t size, uint32_t wr)
{
    wii_gxfifo_store(WII_GX_PI_BASE, 4, base & 0x3FFFFFFFu);
    wii_gxfifo_store(WII_GX_PI_END, 4, (base + size - 4) & 0x3FFFFFFFu);
    wii_gxfifo_store(WII_GX_PI_WPTR, 4, wr & 0x1FFFFFE0u);
}
/* GXSetGPFifo: base lo/hi halves (16-bit stores) */
static void set_gp_base(uint32_t base)
{
    wii_gxfifo_store(WII_GX_CP_BASE_LO, 2, base & 0xFFFF);
    wii_gxfifo_store(WII_GX_CP_BASE_HI, 2, (base >> 16) & 0x3FFF);
}
static void gx_flush(void) { for (int i = 0; i < 8; i++) wii_gxfifo_store(WII_GX_WGPIPE, 4, 0); }
/* __GXSaveCPUFifo: wrPtr = (wptr & 0x1FFFFFE0) + 0x80000000, wrap = bit 29 */
static uint32_t save_wrptr(int* wrap)
{
    uint64_t v = 0;
    CHECK(wii_gxfifo_load(WII_GX_PI_WPTR, 4, &v));
    if (wrap) *wrap = (int)((v >> 29) & 1);
    return (uint32_t)(v & 0x1FFFFFE0u) + 0x80000000u;
}
static void wg8(uint8_t v) { wii_gxfifo_store(WII_GX_WGPIPE, 1, v); }

static uint8_t got_stream[1 << 16]; static size_t got_stream_n; static uint32_t got_stream_frame;
static void stream_sink(uint32_t frame, const uint8_t* d, size_t n) { memcpy(got_stream + got_stream_n, d, n); got_stream_n += n; got_stream_frame = frame; }
static uint32_t got_list_addr[8]; static size_t got_list_len[8]; static uint8_t got_list0[256]; static int got_lists;
static void list_sink(uint32_t frame, uint32_t a, const uint8_t* d, size_t n)
{
    (void)frame;
    if (got_lists == 0) memcpy(got_list0, d, n < sizeof got_list0 ? n : sizeof got_list0);
    if (got_lists < 8) { got_list_addr[got_lists] = a; got_list_len[got_lists] = n; }
    got_lists++;
}

enum { MAIN = 0x806E0160u, MAIN_SIZE = 0x400u, LIST = 0x80400000u, LIST_SIZE = 0x100u };

static uint8_t g_sink[1 << 15];
static size_t g_sink_n;
static unsigned g_frame_hooks;
static void burst_sink(const uint8_t* b) { if (g_sink_n + 32 <= sizeof g_sink) memcpy(g_sink + g_sink_n, b, 32); g_sink_n += 32; }
static void frame_hook(void) { g_frame_hooks++; }
static unsigned g_wg_hook_calls;
static void wg_hook(uint32_t a, unsigned size, uint64_t v) { g_wg_hook_calls++; wii_gxfifo_store(a, size, v); }

/* 17: a ring with g_dcap bytes per room; commits must be whole bursts inside it */
static uint8_t g_dout[1 << 18], g_droom[4096]; static size_t g_dn; static unsigned g_dcap, g_dused, g_dcommits; static uint32_t g_lh;
static uint8_t* d_reserve(unsigned* room) { g_dused = 0; memset(g_droom, 0xEE, sizeof g_droom); *room = g_dcap; return g_droom; }
static void d_commit(unsigned n) { CHECK(n && n % 32 == 0 && g_dused + n <= g_dcap && g_dn + n <= sizeof g_dout); memcpy(g_dout + g_dn, g_droom + g_dused, n); g_dn += n; g_dused += n; g_dcommits++; }
static void d_put32(const uint8_t* b) { CHECK(g_dn + 32 <= sizeof g_dout); memcpy(g_dout + g_dn, b, 32); g_dn += 32; }
static void hash_list(uint32_t f, uint32_t a, const uint8_t* d, size_t n) { (void)f; g_lh = g_lh * 31u + a; for (size_t i = 0; i < n; i++) g_lh = (g_lh ^ d[i]) * 16777619u; }
void wii_wg_st8(uint32_t v); void wii_wg_st16(uint32_t v); void wii_wg_st32(uint32_t v);

int main(void)
{
    wii_mem_init(m1, m2);
    wii_gxfifo_fatal_hook = on_fatal;

    /* 1. only its own addresses: everything else is left to the launcher (CP base is observed, not consumed) */
    wii_gxfifo_init(4096, 4096);
    uint64_t v;
    CHECK(!wii_gxfifo_store(0xCC000024u, 2, 1) && !wii_gxfifo_load(0xCC000038u, 2, &v) && !wii_gxfifo_store(0xCC003000u, 4, 0));
    CHECK(!wii_gxfifo_store(WII_GX_CP_BASE_LO, 2, 0x160) && fatals == 0);

    /* 2. WG pipe store with no CPU FIFO configured: the first full burst is fatal, nothing is written */
    for (int i = 0; i < 32; i++) wg8(0x61);
    CHECK(fatals == 1 && strstr(last, "no CPU FIFO configured"));
    wg8(0x61);                                              /* pipe stays blocked: no overrun, still fatal */
    CHECK(fatals == 2 && wii_gxfifo_pipe_pending() == 32);

    /* 3. stores of 1/2/4/8 bytes are gathered big-endian; memory changes only per 32-byte burst */
    wii_gxfifo_init(4096, 4096); fatals = 0;
    set_gp_base(MAIN); set_cpu_fifo(MAIN, MAIN_SIZE, MAIN);
    CHECK(wii_gxfifo_immediate());
    memset(m1 + (MAIN & 0x01FFFFFF), 0xEE, 64);
    wii_gxfifo_store(WII_GX_WGPIPE, 1, 0x61);
    wii_gxfifo_store(WII_GX_WGPIPE, 2, 0x1234);
    wii_gxfifo_store(WII_GX_WGPIPE, 4, 0x89ABCDEFu);
    wii_gxfifo_store(WII_GX_WGPIPE, 8, 0x0102030405060708ull);
    CHECK(wii_gxfifo_pipe_pending() == 15 && wii_load_u8(MAIN) == 0xEE && save_wrptr(0) == MAIN);
    for (int i = 0; i < 17; i++) wg8((uint8_t)(0xA0 + i));
    CHECK(wii_gxfifo_pipe_pending() == 0 && save_wrptr(0) == MAIN + 32);
    { const uint8_t want[16] = { 0x61, 0x12, 0x34, 0x89, 0xAB, 0xCD, 0xEF, 1, 2, 3, 4, 5, 6, 7, 8, 0xA0 };
      CHECK(!memcmp(m1 + (MAIN & 0x01FFFFFF), want, 16) && wii_load_u8(MAIN + 31) == 0xB0 && wii_load_u8(MAIN + 32) == 0xEE); }
    CHECK(wii_gxfifo_stats()->wg_bytes == 32 && wii_gxfifo_stats()->bursts == 1);
    CHECK(wii_gxfifo_store(WII_GX_WGPIPE, 3, 0) && fatals == 1 && strstr(last, "store of 3 bytes"));   /* odd size: fatal */
    CHECK(wii_gxfifo_pipe_pending() == 0);
    fatals = 0;

    /* 4. PI registers read back as written; write pointer with the wrap bit */
    CHECK(wii_gxfifo_load(WII_GX_PI_BASE, 4, &v) && v == (MAIN & 0x3FFFFFFFu));
    CHECK(wii_gxfifo_load(WII_GX_PI_END, 4, &v) && v == ((MAIN + MAIN_SIZE - 4) & 0x3FFFFFFFu));

    /* 5. immediate mode: bursts go to the host stream in order; drained per frame, buffer emptied */
    CHECK(wii_gxfifo_stream_pending() == 32);
    wii_gxfifo_end_frame();                                 /* no consumer: data stays */
    CHECK(wii_gxfifo_stream_pending() == 32);
    wii_gxfifo_stream_consumer = stream_sink;
    wii_gxfifo_end_frame();
    CHECK(got_stream_n == 32 && got_stream[0] == 0x61 && got_stream[31] == 0xB0 && got_stream_frame == 1 && wii_gxfifo_stream_pending() == 0);
    CHECK(wii_gxfifo_stats()->frames == 2);

    /* 6. immediate-mode ring wrap is normal: wrptr back to base, wrap bit set, stream keeps every byte */
    got_stream_n = 0;
    for (uint32_t i = 32; i < MAIN_SIZE; i++) wg8((uint8_t)i);
    int wrap = 0;
    CHECK(save_wrptr(&wrap) == MAIN && wrap == 1 && fatals == 0 && wii_gxfifo_stats()->wraps == 1);
    wg8(0x5A); for (int i = 1; i < 32; i++) wg8(0);
    CHECK(wii_load_u8(MAIN) == 0x5A && wii_load_u8(MAIN + MAIN_SIZE - 1) == (uint8_t)(MAIN_SIZE - 1));
    wii_gxfifo_end_frame();
    CHECK(got_stream_n == MAIN_SIZE - 32 + 32 && got_stream[0] == 32 && got_stream[MAIN_SIZE - 33] == (uint8_t)(MAIN_SIZE - 1) && got_stream[MAIN_SIZE - 32] == 0x5A);
    set_cpu_fifo(MAIN, MAIN_SIZE, MAIN);                    /* writing the pointer clears the wrap bit */
    CHECK(save_wrptr(&wrap) == MAIN && wrap == 0);

    /* 7. display list (GXBeginDisplayList .. GXEndDisplayList): real size, record with the exact bytes */
    wii_gxfifo_list_consumer = list_sink; got_lists = 0;
    gx_flush();                                             /* Begin: GXFlush first (pipe now holds 0 bytes) */
    set_cpu_fifo(LIST, LIST_SIZE, LIST);
    CHECK(!wii_gxfifo_immediate() && got_lists == 0);
    const uint64_t stream_before = wii_gxfifo_stats()->stream_bytes;
    for (int i = 0; i < 40; i++) wg8((uint8_t)(i + 1));     /* 40 command bytes */
    gx_flush();                                             /* End: GXFlush, then __GXSaveCPUFifo */
    const uint32_t size = save_wrptr(&wrap) - LIST;
    CHECK(size == 64 && wrap == 0 && wii_gxfifo_pipe_pending() == 8);   /* 40 + 32 pad = 2 bursts, 8 pad bytes left */
    CHECK(wii_load_u8(LIST) == 1 && wii_load_u8(LIST + 39) == 40 && wii_load_u8(LIST + 40) == 0);
    CHECK(wii_gxfifo_stats()->stream_bytes == stream_before);   /* list bytes never reach the GP stream */
    set_cpu_fifo(MAIN, MAIN_SIZE, MAIN);                    /* End: GXSetCPUFifo(old): pad dropped, list queued */
    CHECK(fatals == 0 && wii_gxfifo_pipe_pending() == 0 && wii_gxfifo_stats()->pad_dropped == 8);
    wii_gxfifo_end_frame();
    CHECK(got_lists == 1 && got_list_addr[0] == LIST && got_list_len[0] == 64 && got_list0[0] == 1 && got_list0[39] == 40 && got_list0[63] == 0);
    CHECK(wii_gxfifo_immediate());

    /* 8. non-zero bytes left in the pipe when the FIFO is reprogrammed: fatal (they would be lost) */
    set_cpu_fifo(LIST, LIST_SIZE, LIST);
    wg8(0x61); wg8(0x00);
    wii_gxfifo_store(WII_GX_PI_BASE, 4, MAIN & 0x3FFFFFFFu);
    CHECK(fatals == 1 && strstr(last, "non-zero byte"));
    fatals = 0;

    /* 9. display list overflow (wrap of a non-GP FIFO): fatal, the SDK would see the wrap flag */
    wii_gxfifo_init(4096, 4096); got_lists = 0;
    set_gp_base(MAIN); set_cpu_fifo(LIST, LIST_SIZE, LIST);
    memset(m1 + (LIST & 0x01FFFFFF), 0x77, LIST_SIZE);
    for (uint32_t i = 0; i < LIST_SIZE - 32; i++) wg8(1);
    CHECK(fatals == 0);
    for (int i = 0; i < 32; i++) wg8(2);                    /* last burst ends at base+size >= end */
    CHECK(fatals == 1 && strstr(last, "overflow"));
    CHECK(save_wrptr(&wrap) == LIST && wrap == 1 && wii_load_u8(LIST) == 1);   /* start of the list not overwritten */
    fatals = 0;

    /* 10. bounded host stream: full = fatal, nothing dropped or overwritten */
    wii_gxfifo_init(64, 4096); wii_gxfifo_stream_consumer = 0;
    set_gp_base(MAIN); set_cpu_fifo(MAIN, MAIN_SIZE, MAIN);
    for (int i = 0; i < 64; i++) wg8(3);
    CHECK(fatals == 0 && wii_gxfifo_stream_pending() == 64);
    for (int i = 0; i < 32; i++) wg8(4);
    CHECK(fatals == 1 && strstr(last, "stream full") && wii_gxfifo_stream_pending() == 64 && save_wrptr(0) == MAIN + 64);
    fatals = 0;

    /* 11. bounded display-list queue: full = fatal */
    wii_gxfifo_init(4096, 64); wii_gxfifo_list_consumer = 0;
    set_gp_base(MAIN);
    set_cpu_fifo(LIST, LIST_SIZE, LIST);
    for (int i = 0; i < 64; i++) wg8(5);                    /* 64-byte list: 8 + 64 > 64 */
    set_cpu_fifo(MAIN, MAIN_SIZE, MAIN);
    CHECK(fatals == 1 && strstr(last, "queue full"));
    fatals = 0;

    /* 12. FIFO outside guest RAM: fatal */
    wii_gxfifo_init(4096, 4096);
    set_cpu_fifo(0x8C000000u, 0x100, 0x8C000000u);          /* phys 0x0C000000: MMIO, not RAM */
    for (int i = 0; i < 32; i++) wg8(6);
    CHECK(fatals == 1 && strstr(last, "not in guest RAM"));

    /* 13. the pipe is the whole 32-byte line: psq_st of a pair writes ps0 at 0xCC008000 and ps1 at 0xCC008004
     *     (the XF matrix loads lost every second float before this) */
    wii_gxfifo_init(4096, 4096); fatals = 0;
    set_gp_base(MAIN); set_cpu_fifo(MAIN, MAIN_SIZE, MAIN);
    wii_gxfifo_store(WII_GX_WGPIPE, 4, 0x3F800000u);
    wii_gxfifo_store(WII_GX_WGPIPE + 4, 4, 0x40000000u);
    wii_gxfifo_store(WII_GX_WGPIPE + 0x1C, 1, 0x7E);
    CHECK(wii_gxfifo_pipe_pending() == 9 && fatals == 0);
    CHECK(!wii_gxfifo_store(WII_GX_WGPIPE + 0x20, 4, 0));                       /* next line: not the pipe */
    for (int i = 0; i < 23; i++) wg8(0);
    CHECK(wii_load_u32(MAIN) == 0x3F800000u && wii_load_u32(MAIN + 4) == 0x40000000u && wii_load_u8(MAIN + 8) == 0x7E);

    /* 14. random store sizes across many lines (the in-line fast path and the straddling byte loop): the stream is
     *     exactly the big-endian bytes of every store, in order */
    wii_gxfifo_init(1 << 16, 4096); fatals = 0;
    set_gp_base(MAIN); set_cpu_fifo(MAIN, MAIN_SIZE, MAIN);
    wii_gxfifo_stream_consumer = stream_sink; got_stream_n = 0;
    {
        static uint8_t want[1 << 15]; size_t n = 0; uint32_t r = 12345;
        while (n < 30000) {
            r = r * 1103515245u + 12345u;
            const unsigned size = 1u << ((r >> 16) & 3);
            const uint64_t val = ((uint64_t)(r * 2654435761u) << 32) | (r ^ 0x9E3779B9u);
            for (unsigned i = 0; i < size; i++) want[n + i] = (uint8_t)(val >> (8 * (size - 1 - i)));
            wii_gxfifo_store(WII_GX_WGPIPE + ((r >> 20) & 4), size, val);
            n += size;
        }
        const size_t whole = n / 32 * 32;
        CHECK(wii_gxfifo_pipe_pending() == n - whole && fatals == 0);
        wii_gxfifo_end_frame();
        CHECK(got_stream_n == whole && !memcmp(got_stream, want, whole));
    }

    /* 15. GX thread mode: a stream sink gets every immediate-mode burst in order (same bytes as the stream above),
     *     the host stream stays empty (no consumer call, no stream-full fatal even with a 32-byte stream), the
     *     frame hook runs once per end_frame, display lists still go to memory + the list queue */
    wii_gxfifo_init(32, 4096); fatals = 0;
    set_gp_base(MAIN); set_cpu_fifo(MAIN, MAIN_SIZE, MAIN);
    wii_gxfifo_stream_consumer = stream_sink; got_stream_n = 0;
    wii_gxfifo_stream_sink = burst_sink; g_sink_n = 0;
    wii_gxfifo_frame_hook = frame_hook; g_frame_hooks = 0;
    {
        static uint8_t want[1 << 15]; size_t n = 0; uint32_t r = 777;
        while (n < 30000) {
            r = r * 1103515245u + 12345u;
            const unsigned size = 1u << ((r >> 16) & 3);
            const uint64_t val = ((uint64_t)(r * 2654435761u) << 32) | (r ^ 0x9E3779B9u);
            for (unsigned i = 0; i < size; i++) want[n + i] = (uint8_t)(val >> (8 * (size - 1 - i)));
            wii_gxfifo_store(WII_GX_WGPIPE + ((r >> 20) & 4), size, val);
            n += size;
        }
        const size_t whole = n / 32 * 32;
        CHECK(fatals == 0 && g_sink_n == whole && !memcmp(g_sink, want, whole));
        CHECK(wii_gxfifo_stream_pending() == 0);
        wii_gxfifo_end_frame();
        CHECK(got_stream_n == 0 && g_frame_hooks == 1 && wii_gxfifo_stats()->stream_bytes >= whole);
        /* a display list in sink mode: memory + list record, not the sink (pad the pipe first, as GXFlush does) */
        while (wii_gxfifo_pipe_pending()) wg8(0);
        CHECK(g_sink_n == whole + 32 && fatals == 0);
        const size_t before = g_sink_n;
        set_cpu_fifo(LIST, LIST_SIZE, LIST);
        for (int i = 0; i < 32; i++) wg8((uint8_t)(0x40 + i));
        set_cpu_fifo(MAIN, MAIN_SIZE, MAIN);
        CHECK(g_sink_n == before && wii_load_u8(LIST) == 0x40 && wii_load_u8(LIST + 31) == 0x5F && fatals == 0);
        wii_gxfifo_end_frame();
        CHECK(g_frame_hooks == 2);
    }
    wii_gxfifo_stream_sink = NULL; wii_gxfifo_frame_hook = NULL;

    /* 16. wii_wgpipe.h fast path: guest stores through wii_store_u8/16/32/64 (the recompiled code's helpers) with the
     *     fast path on give the same stream, FIFO memory and byte count as the old hook path; straddling stores
     *     (8 bytes at 28) still go through the hook into the same buffer */
    {
        static uint8_t out[2][1 << 15]; size_t outn[2]; uint64_t wgb[2]; unsigned long long fast_before = 0;
        static uint8_t ram[2][4096];
        for (int mode = 0; mode < 2; mode++) {
            wii_gxfifo_init(1 << 16, 4096); fatals = 0;
            set_gp_base(MAIN); set_cpu_fifo(MAIN, MAIN_SIZE, MAIN);
            wii_gxfifo_stream_consumer = stream_sink; got_stream_n = 0;
            wii_wgpipe_store_hook = wg_hook;
            wii_wg_fast = mode;
            fast_before = wii_wg_fast_stores;
            size_t n = 0; uint32_t r = 4242;
            while (n < 30000) {
                r = r * 1103515245u + 12345u;
                const unsigned size = 1u << ((r >> 16) & 3);
                const uint64_t val = ((uint64_t)(r * 2654435761u) << 32) | (r ^ 0x9E3779B9u);
                const uint32_t a = WII_GX_WGPIPE + ((r >> 20) & 4);
                if (size == 1) wii_store_u8(a, (uint8_t)val); else if (size == 2) wii_store_u16(a, (uint16_t)val);
                else if (size == 4) wii_store_u32(a, (uint32_t)val); else wii_store_u64(a, val);
                n += size;
            }
            while (wii_gxfifo_pipe_pending()) wii_store_u8(WII_GX_WGPIPE, 0);
            wii_gxfifo_end_frame();
            memcpy(out[mode], got_stream, got_stream_n); outn[mode] = got_stream_n;
            wgb[mode] = wii_gxfifo_stats()->wg_bytes;
            memcpy(ram[mode], m1 + (MAIN & 0x3FFFFFFFu), sizeof ram[mode]);
            CHECK(fatals == 0);
            CHECK(mode == 0 ? wii_wg_fast_stores == fast_before : wii_wg_fast_stores - fast_before > 6000);
            CHECK(mode == 0 ? g_wg_hook_calls > 0 : 1);
            g_wg_hook_calls = 0;
        }
        CHECK(outn[0] == outn[1] && outn[0] >= 30000 && !memcmp(out[0], out[1], outn[0]));
        CHECK(wgb[0] == wgb[1] && wgb[0] == outn[0]);
        CHECK(!memcmp(ram[0], ram[1], sizeof ram[0]));
        wii_wg_fast = 0; wii_wgpipe_store_hook = NULL;
    }

    /* 17. direct mode (GX thread): the same random work through the gather buffer (0) and straight into the ring's room (1):
     *     1/2/4/8-byte stores through every store helper, flushes at any byte, write pointer reads, switches to a display
     *     list and back with only zero padding in the pipe. Same stream, same lists, same registers, same counts. */
    for (int seed = 1; seed <= 40; seed++) {
        static uint8_t out[2][1 << 17]; size_t outn[2]; uint32_t regs[2][400]; unsigned nr[2]; WiiGxFifoStats st[2]; uint32_t lh[2];
        for (int mode = 0; mode < 2; mode++) {
            wii_gxfifo_init(64, 1 << 16); fatals = 0; g_dn = 0; g_dcommits = 0; g_lh = 1; g_dcap = 32u << (seed % 8);
            wii_gxfifo_list_consumer = hash_list; wii_gxfifo_stream_sink = d_put32; wii_gxfifo_frame_hook = frame_hook;
            wii_gxfifo_ring_reserve = mode ? d_reserve : NULL; wii_gxfifo_ring_commit = mode ? d_commit : NULL;
            wii_wgpipe_store_hook = wg_hook; wii_wg_fast = 1;
            set_gp_base(MAIN); set_cpu_fifo(MAIN, MAIN_SIZE, MAIN);
            uint32_t r = 77u * (uint32_t)seed; size_t n = 0; nr[mode] = 0;
            int list = 0;
            while (n < 60000) {
                r = r * 1103515245u + 12345u;
                const uint32_t x = r >> 8; const uint64_t val = ((uint64_t)(r * 2654435761u) << 32) | (r ^ 0x9E3779B9u);
                const unsigned what = x % 512; uint64_t o = 0;
                if (what == 0) wii_gxfifo_flush();
                else if (what == 1 && nr[mode] < 400) { CHECK(wii_gxfifo_load(WII_GX_PI_WPTR, 4, &o)); regs[mode][nr[mode]++] = (uint32_t)o; }
                else if (what == 2) wii_gxfifo_end_frame();
                else if (what == 3 && nr[mode] < 400) regs[mode][nr[mode]++] = wii_gxfifo_pipe_pending() | (uint32_t)wii_gxfifo_stats()->wg_bytes << 8;
                else if (what <= 5) {                    /* GXFlush, then the other FIFO */
                    for (int i = 0; i < 8; i++) wii_wg_st32(0);
                    n += 32; list = !list;
                    if (list) set_cpu_fifo(LIST, 0x4000, LIST); else set_cpu_fifo(MAIN, MAIN_SIZE, MAIN);
                } else if (list && what > 40) continue;   /* lists stay short */
                else switch (x >> 9 & 7) {
                    case 0: wii_wg_st8((uint32_t)val & 0xFF); n += 1; break;
                    case 1: wii_wg_st16((uint32_t)val & 0xFFFF); n += 2; break;
                    case 2: case 3: wii_wg_st32((uint32_t)val); n += 4; break;
                    case 4: wii_store_u8(WII_GX_WGPIPE, (uint8_t)val); n += 1; break;
                    case 5: wii_store_u16(WII_GX_WGPIPE, (uint16_t)val); n += 2; break;
                    case 6: wii_store_u32(WII_GX_WGPIPE + (x >> 12 & 4), (uint32_t)val); n += 4; break;
                    default: wii_store_u64(WII_GX_WGPIPE, val); n += 8; break;
                }
            }
            if (list) { for (int i = 0; i < 8; i++) wii_wg_st32(0); set_cpu_fifo(MAIN, MAIN_SIZE, MAIN); }
            wii_gxfifo_end_frame();
            CHECK(fatals == 0);
            CHECK(mode ? g_dcommits > 20 : g_dcommits == 0);
            st[mode] = *wii_gxfifo_stats(); lh[mode] = g_lh; outn[mode] = g_dn; memcpy(out[mode], g_dout, g_dn);
        }
        CHECK(outn[0] == outn[1] && outn[0] > 20000 && !memcmp(out[0], out[1], outn[0]));
        CHECK(lh[0] == lh[1] && st[0].list_records == st[1].list_records && st[0].list_records > 0);
        CHECK(nr[0] == nr[1] && nr[0] > 5 && !memcmp(regs[0], regs[1], nr[0] * 4));
        CHECK(st[0].bursts == st[1].bursts && st[0].stream_bytes == st[1].stream_bytes && st[0].wraps == st[1].wraps && st[0].wraps > 0);
        CHECK(st[0].pad_dropped == st[1].pad_dropped && st[0].wg_bytes == st[1].wg_bytes);
    }
    wii_gxfifo_ring_reserve = NULL; wii_gxfifo_ring_commit = NULL; wii_wg_fast = 0; wii_wgpipe_store_hook = NULL;

    wii_gxfifo_free();
    printf("wii_gxfifo: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
