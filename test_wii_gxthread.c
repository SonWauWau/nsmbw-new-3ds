/* test_wii_gxthread.c - wii_gxthread (host pthread build; run also under -fsanitize=thread).
 * A producer puts a pseudo-random byte stream in 32-byte bursts with random publish / sync points; the consumer
 * checks every byte arrives once, in order (running position + content), that sync() returns only after the
 * consumer saw everything put before it, that a tiny ring makes the producer wait (and nothing is lost), and that
 * pieces never cross the ring end. */
#include "wii_gxthread.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint8_t byte_at(uint64_t i) { uint64_t x = i * 0x9E3779B97F4A7C15ull; x ^= x >> 29; return (uint8_t)(x * 0xBF58476D1CE4E5B9ull >> 56); }

static uint64_t g_seen;          /* consumer: bytes seen (only the consumer writes it while running) */
static unsigned g_bad, g_cross;
static size_t g_cap;
static const uint8_t* g_ring_lo;
static unsigned g_slow;          /* consumer delay per piece (us) */
static unsigned g_cur_yes, g_cur_no;   /* wii_gxthread_is_current() inside the consumer */
static void consume(const uint8_t* d, size_t n)
{
    if (wii_gxthread_is_current()) g_cur_yes++; else g_cur_no++;
    if (!g_ring_lo || d < g_ring_lo) g_ring_lo = d;
    if ((size_t)(d - g_ring_lo) + n > g_cap) g_cross++;
    for (size_t i = 0; i < n; i++) if (d[i] != byte_at(g_seen + i)) { g_bad++; break; }
    g_seen += n;
    if (g_slow) { struct timespec ts = { 0, (long)g_slow * 1000 }; nanosleep(&ts, NULL); }
}
static uint64_t clk(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }

static int g_reserve;            /* producer: 0 = put32, 1 = reserve / commit in random portions, 2 = both mixed */
static void run(size_t ring, uint64_t total, unsigned slow, unsigned seed, const char* name)
{
    g_seen = 0; g_bad = 0; g_cross = 0; g_cap = ring; g_ring_lo = NULL; g_slow = slow;
    CHECK(wii_gxthread_start(ring, consume, 2) == 0, "%s: start", name);
    srand(seed);
    uint8_t b[32];
    uint64_t put = 0;
    unsigned syncs_bad = 0;
    while (put < total) {
        if (g_reserve == 1 || (g_reserve == 2 && rand() % 3)) {
            unsigned room = 0;
            uint8_t* p = wii_gxthread_reserve(&room);
            if (!room || room % 32 || room > WII_GXTHREAD_PUBLISH || room > ring) { CHECK(0, "%s: room %u", name, room); break; }
            for (unsigned at = 0; at < room;) {            /* the room stays valid over several commits */
                const unsigned n = 32 * (1 + (unsigned)rand() % (room / 32)), m = n < room - at ? n : room - at;
                for (unsigned i = 0; i < m; i++) p[at + i] = byte_at(put + i);
                wii_gxthread_commit(m);
                at += m; put += m;
                if (rand() % 4 == 0) break;                /* left early: the rest is reserved again */
            }
        } else {
            for (int i = 0; i < 32; i++) b[i] = byte_at(put + i);
            wii_gxthread_put32(b);
            put += 32;
        }
        const int r = rand() % 1000;
        if (r < 3) wii_gxthread_publish();
        else if (r < 5) {
            wii_gxthread_sync();
            if (g_seen != put) syncs_bad++;       /* the consumer is idle now: reading g_seen is ordered by the lock */
        }
    }
    wii_gxthread_sync();
    CHECK(g_seen == put, "%s: after the last sync the consumer saw %llu of %llu bytes", name, (unsigned long long)g_seen, (unsigned long long)put);
    CHECK(syncs_bad == 0, "%s: %u syncs returned before the consumer had everything", name, syncs_bad);
    wii_gxthread_stop();
    CHECK(!wii_gxthread_running(), "%s: still running after stop", name);
    CHECK(g_bad == 0, "%s: %u pieces with wrong bytes (order / content)", name, g_bad);
    CHECK(g_cross == 0, "%s: %u pieces crossed the ring end", name, g_cross);
    const WiiGxThreadStats* s = wii_gxthread_stats();
    CHECK(s->bytes == put, "%s: stats bytes %llu", name, (unsigned long long)s->bytes);
    printf("%s: %llu bytes, %llu publishes, %llu wakeups, %llu syncs (%llu waited), %llu ring-full waits, %llu pieces\n", name,
           (unsigned long long)put, (unsigned long long)s->publishes, (unsigned long long)s->wakeups, (unsigned long long)s->syncs,
           (unsigned long long)s->sync_waits, (unsigned long long)s->full_waits, (unsigned long long)s->pieces);
    if (slow) CHECK(s->full_waits > 0, "%s: a slow consumer on a tiny ring never made the producer wait", name);
}

int main(void)
{
    wii_gxthread_clock = clk;
    CHECK(wii_gxthread_start(100, consume, 2) != 0, "ring size not a multiple of 32 accepted");
    CHECK(wii_gxthread_start(64, NULL, 2) != 0, "NULL consumer accepted");
    run(1 << 20, 8u << 20, 0, 1, "1 MB ring, fast consumer");
    run(96, 1u << 20, 0, 2, "96-byte ring (3 bursts), fast consumer");
    run(4096, 256u << 10, 20, 3, "4 KB ring, slow consumer");
    run(160, 64u << 10, 5, 4, "160-byte ring, slow consumer");
    for (g_reserve = 1; g_reserve <= 2; g_reserve++) {
        run(1 << 20, 8u << 20, 0, 5, "reserve/commit, 1 MB ring");
        run(96, 1u << 20, 0, 6, "reserve/commit, 96-byte ring");
        run(4096, 256u << 10, 20, 7, "reserve/commit, 4 KB ring, slow consumer");
        run(12320, 2u << 20, 0, 8, "reserve/commit, 12320-byte ring");
    }
    g_reserve = 0;
    /* stop without any data, and start again after a stop */
    CHECK(wii_gxthread_start(1024, consume, 2) == 0, "restart");
    wii_gxthread_sync();
    wii_gxthread_stop();
    CHECK(!wii_gxthread_running(), "empty stop");
    /* send / wait: the producer looks, waits a little, and only reads the consumer's count once it is there */
    CHECK(wii_gxthread_start(1 << 16, consume, 2) == 0, "start for send / wait");
    g_seen = 0; g_ring_lo = NULL; g_cap = 1 << 16; g_bad = 0; g_slow = 300;
    uint64_t sent = 0; unsigned not_yet = 0, early = 0, late = 0, timeouts = 0;
    for (int k = 0; k < 300; k++) {
        const unsigned bursts = 1 + (unsigned)rand() % 200;
        for (unsigned q = 0; q < bursts; q++, sent += 32) { uint8_t b[32]; for (int i = 0; i < 32; i++) b[i] = byte_at(sent + i); wii_gxthread_put32(b); }
        const uint32_t m = wii_gxthread_send();
        const uint64_t want = sent;
        if (k % 3 == 0) { uint8_t b[32]; for (int i = 0; i < 32; i++) b[i] = byte_at(sent + i); wii_gxthread_put32(b); sent += 32; }   /* more after the mark */
        int r = wii_gxthread_wait(m, 0);
        if (!r) not_yet++;
        while (!r) {
            const uint64_t t0 = clk();
            r = wii_gxthread_wait(m, 50000);             /* 50 us */
            const uint64_t t = clk() - t0;
            if (!r) { timeouts++; if (t < 50000) early++; if (t > 50000000) late++; }
        }
        if (k % 3) { if (g_seen != want) CHECK(0, "send / wait: %llu of %llu bytes seen", (unsigned long long)g_seen, (unsigned long long)want); }
        CHECK(wii_gxthread_wait(m, 0) == 1, "a mark once reached stays reached");
    }
    CHECK(not_yet > 100 && timeouts > 100 && !early, "send / wait: %u not done at once, %u timeouts, %u too early, %u over 50 ms", not_yet, timeouts, early, late);
    printf("send / wait: 300 marks, %u not reached at once, %u timeouts (%u over 50 ms)\n", not_yet, timeouts, late);
    wii_gxthread_sync();
    CHECK(g_seen == sent && !g_bad, "send / wait: everything at the end");
    const WiiGxThreadStats* fs = wii_gxthread_stats();
    CHECK(fs->fr_n > 100 && fs->fr_n <= 301 && fs->fr_wait > 0 && fs->fr_body > 0, "frame parts: %llu frames", (unsigned long long)fs->fr_n);
    wii_gxthread_stop();
    g_slow = 0;
    /* is_current (stop_and_wait on the 3DS must not join the GX thread from inside it) */
    CHECK(!wii_gxthread_is_current(), "is_current true while stopped");
    CHECK(wii_gxthread_start(1024, consume, 2) == 0, "start for is_current");
    CHECK(!wii_gxthread_is_current(), "is_current true on the producer thread");
    g_cur_yes = g_cur_no = 0; g_seen = 0; g_ring_lo = NULL; g_cap = 1024;
    for (unsigned i = 0; i < 64; i++) { uint8_t b[32]; for (int k = 0; k < 32; k++) b[k] = byte_at(i * 32ull + k); wii_gxthread_put32(b); }
    wii_gxthread_publish();
    wii_gxthread_sync();
    CHECK(g_cur_yes > 0 && g_cur_no == 0, "is_current inside the consumer: %u yes, %u no", g_cur_yes, g_cur_no);
    wii_gxthread_stop();
    CHECK(!wii_gxthread_is_current(), "is_current true after stop");
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
