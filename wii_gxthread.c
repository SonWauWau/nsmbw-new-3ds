/* wii_gxthread.c - the GX front-end on its own thread (see wii_gxthread.h). */
#define _POSIX_C_SOURCE 200809L
#include "wii_gxthread.h"
#include <stdlib.h>
#include <string.h>

void* (*wii_gxthread_alloc)(size_t) = malloc;    /* 3DS: linear heap (main.c), the app heap is 96 MB on hardware */
void (*wii_gxthread_free)(void*) = free;

uint64_t (*wii_gxthread_clock)(void);

#if defined(__3DS__)
#  include <3ds.h>
typedef LightLock wlock;
typedef CondVar   wcond;
static void lk_init(wlock* l) { LightLock_Init(l); }
static void lk(wlock* l) { LightLock_Lock(l); }
static void ulk(wlock* l) { LightLock_Unlock(l); }
static void cv_init(wcond* c) { CondVar_Init(c); }
static void cv_wait(wcond* c, wlock* l) { CondVar_Wait(c, l); }
static void cv_signal(wcond* c) { CondVar_Signal(c); }
static void cv_broadcast(wcond* c) { CondVar_Broadcast(c); }
typedef u64 wdeadline;                                                /* as wii_dvdthread.c */
static wdeadline deadline(uint64_t ns) { return svcGetSystemTick() + (u64)(ns * (SYSCLOCK_ARM11 / 1e9)); }
static int cv_wait_until(wcond* c, wlock* l, const wdeadline* d)      /* 0 = time over */
{
    const s64 left = (s64)(*d - svcGetSystemTick());
    if (left <= 0) return 0;
    CondVar_WaitTimeout(c, l, (s64)((double)left * (1e9 / SYSCLOCK_ARM11)) + 1);
    return 1;                                                         /* the caller looks again; the clock decides */
}
static Thread g_thread;
#else
#  include <errno.h>
#  include <pthread.h>
#  include <time.h>
typedef pthread_mutex_t wlock;
typedef pthread_cond_t  wcond;
static void lk_init(wlock* l) { pthread_mutex_init(l, NULL); }
static void lk(wlock* l) { pthread_mutex_lock(l); }
static void ulk(wlock* l) { pthread_mutex_unlock(l); }
static void cv_init(wcond* c)
{
    pthread_condattr_t a;
    pthread_condattr_init(&a); pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(c, &a); pthread_condattr_destroy(&a);
}
static void cv_wait(wcond* c, wlock* l) { pthread_cond_wait(c, l); }
static void cv_signal(wcond* c) { pthread_cond_signal(c); }
static void cv_broadcast(wcond* c) { pthread_cond_broadcast(c); }
typedef struct timespec wdeadline;
static wdeadline deadline(uint64_t ns)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    const uint64_t s = (uint64_t)t.tv_nsec + ns % 1000000000ull;
    t.tv_sec += (time_t)(ns / 1000000000ull + s / 1000000000ull); t.tv_nsec = (long)(s % 1000000000ull);
    return t;
}
static int cv_wait_until(wcond* c, wlock* l, const wdeadline* d) { return pthread_cond_timedwait(c, l, d) != ETIMEDOUT; }
static pthread_t g_thread;
#endif

static struct {
    uint8_t* ring;
    uint32_t cap;
    WiiGxThreadConsumeFn consume;
    int running;
    /* producer only */
    uint32_t w, wpos, pub_last, rd_seen;
    /* shared, under mu */
    wlock mu;
    wcond cv_data, cv_prog;
    uint32_t pub, rd;          /* byte counts (mod 2^32): published, consumed */
    int cons_waiting, prod_waiting, quit;
} T;
static WiiGxThreadStats S;
/* frame parts (stats fr_*), producer only: when the frame / its stream began, bytes and busy time at that point */
static struct { uint64_t t_sync, t_small, t_pub, t_send, bytes; uint32_t busy; int open; } F;
static uint32_t g_busy32;                        /* S.busy_ticks, low half: the producer may read it at any time (atomic; differences within a frame) */

static uint64_t now(void) { return wii_gxthread_clock ? wii_gxthread_clock() : 0; }

/* the consumer: everything published, in order, in pieces of at most PIECE bytes (rd advances after each, so a
   producer waiting for ring space or in sync sees progress) */
#define PIECE (64u * 1024u)
static void consumer_loop(void)
{
    uint32_t rpos = 0;
    lk(&T.mu);
    for (;;) {
        while (T.pub == T.rd && !T.quit) { T.cons_waiting = 1; cv_wait(&T.cv_data, &T.mu); }
        T.cons_waiting = 0;
        if (T.pub == T.rd) break;                      /* quit with nothing left */
        uint32_t n = T.pub - T.rd;
        if (n > PIECE) n = PIECE;
        if (n > T.cap - rpos) n = T.cap - rpos;        /* contiguous: up to the ring end */
        ulk(&T.mu);
        const uint64_t t0 = now();
        T.consume(T.ring + rpos, n);
        S.busy_ticks += now() - t0;
        __atomic_store_n(&g_busy32, (uint32_t)S.busy_ticks, __ATOMIC_RELAXED);
        S.pieces++;
        rpos += n;
        if (rpos == T.cap) rpos = 0;
        lk(&T.mu);
        T.rd += n;
        if (T.prod_waiting) cv_broadcast(&T.cv_prog);
    }
    ulk(&T.mu);
}

#if defined(__3DS__)
static void thread_main(void* arg) { (void)arg; consumer_loop(); }
#else
static void* thread_main(void* arg) { (void)arg; consumer_loop(); return NULL; }
#endif

int wii_gxthread_start(size_t ring_bytes, WiiGxThreadConsumeFn consume, int core)
{
    if (T.running || !consume || ring_bytes < 64 || ring_bytes % 32 || ring_bytes > 0x40000000u) return -1;
    memset(&T, 0, sizeof T);
    memset(&S, 0, sizeof S);
    memset(&F, 0, sizeof F);
    T.ring = (uint8_t*)wii_gxthread_alloc(ring_bytes);
    if (!T.ring) return -1;
    T.cap = (uint32_t)ring_bytes;
    T.consume = consume;
    lk_init(&T.mu);
    cv_init(&T.cv_data);
    cv_init(&T.cv_prog);
#if defined(__3DS__)
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    g_thread = threadCreate(thread_main, NULL, 128 * 1024, prio, core, false);
    if (!g_thread) { wii_gxthread_free(T.ring); T.ring = NULL; return -1; }
#else
    (void)core;
    if (pthread_create(&g_thread, NULL, thread_main, NULL)) { wii_gxthread_free(T.ring); T.ring = NULL; return -1; }
#endif
    T.running = 1;
    return 0;
}

int wii_gxthread_running(void) { return T.running; }
int wii_gxthread_is_current(void)
{
    if (!T.running) return 0;
#if defined(__3DS__)
    return threadGetCurrent() == g_thread;
#else
    return pthread_equal(pthread_self(), g_thread);
#endif
}

void wii_gxthread_publish(void)
{
    if (!T.running || T.w == T.pub_last) return;
    lk(&T.mu);
    T.pub = T.w;
    if (T.cons_waiting) { cv_signal(&T.cv_data); S.wakeups++; }
    ulk(&T.mu);
    T.pub_last = T.w;
    S.publishes++;
    if (!F.t_pub && S.bytes - F.bytes > 1024) { F.t_pub = now(); F.busy = __atomic_load_n(&g_busy32, __ATOMIC_RELAXED); }
}

static void wait_room(uint32_t n)
{
    if (T.cap - (T.w - T.rd_seen) < n) {             /* ring full as last seen: refresh, wait if really full */
        wii_gxthread_publish();
        const uint64_t t0 = now();
        int waited = 0;
        lk(&T.mu);
        while (T.cap - (T.w - T.rd) < n) { waited = 1; T.prod_waiting = 1; cv_wait(&T.cv_prog, &T.mu); }
        T.prod_waiting = 0;
        T.rd_seen = T.rd;
        ulk(&T.mu);
        if (waited) { S.full_waits++; S.full_ticks += now() - t0; }
    }
}

void wii_gxthread_commit(unsigned n)
{
    T.wpos += n;
    if (T.wpos == T.cap) T.wpos = 0;
    T.w += n;
    S.bytes += n;
    if (T.w - T.pub_last >= WII_GXTHREAD_PUBLISH) wii_gxthread_publish();
}

void wii_gxthread_put32(const uint8_t* burst)
{
    wait_room(32);
    memcpy(T.ring + T.wpos, burst, 32);
    wii_gxthread_commit(32);
}

uint8_t* wii_gxthread_reserve(unsigned* room)
{
    uint32_t n = WII_GXTHREAD_PUBLISH;
    if (n > T.cap / 2) n = T.cap / 2 & ~31u;         /* a small ring (tests) */
    if (n > T.cap - T.wpos) n = T.cap - T.wpos;      /* contiguous: up to the ring end */
    wait_room(n);
    *room = n;
    return T.ring + T.wpos;
}

static void frame_done(void)                      /* the producer has seen the consumer at the last send's mark */
{
    const uint64_t te = now();
    F.open = 0;
    if (F.t_pub && F.t_sync) {                       /* the end of a frame with stream */
        S.fr_n++;
        S.fr_begin += F.t_small - F.t_sync; S.fr_lead += F.t_pub - F.t_small; S.fr_body += F.t_send - F.t_pub; S.fr_wait += te - F.t_send;
        const uint32_t busy = __atomic_load_n(&g_busy32, __ATOMIC_RELAXED) - F.busy;
        if (te - F.t_pub > busy) S.fr_starved += te - F.t_pub - busy;
    }
    if (F.t_pub || !F.t_sync) F.t_sync = te;         /* else: a sync with (nearly) no stream before it belongs to the frame's begin */
    F.t_small = te; F.t_pub = 0; F.bytes = S.bytes;
}

uint32_t wii_gxthread_send(void)
{
    if (!T.running) return 0;
    F.t_send = now();
    wii_gxthread_publish();
    S.syncs++;
    F.open = 1;
    return T.w;
}

int wii_gxthread_wait(uint32_t mark, uint64_t ns)
{
    if (!T.running) return 1;
    int r = 1;
    lk(&T.mu);
    #define REACHED ((int32_t)(T.rd - mark) >= 0)
    if (!REACHED) {
        if (!ns) r = 0;
        else {
            const uint64_t t0 = now();
            const int limited = ns < 1000000000000ull;               /* anything longer: no limit */
            const wdeadline d = deadline(limited ? ns : 0);
            while (!REACHED) {
                T.prod_waiting = 1;
                if (!limited) cv_wait(&T.cv_prog, &T.mu);
                else if (!cv_wait_until(&T.cv_prog, &T.mu, &d)) { r = REACHED; break; }
            }
            T.prod_waiting = 0;
            S.sync_waits++;
            S.sync_ticks += now() - t0;
        }
    }
    #undef REACHED
    T.rd_seen = T.rd;
    ulk(&T.mu);
    if (r && F.open) frame_done();
    return r;
}

void wii_gxthread_sync(void)
{
    if (T.running) wii_gxthread_wait(wii_gxthread_send(), UINT64_MAX);
}

void wii_gxthread_stop(void)
{
    if (!T.running) return;
    wii_gxthread_sync();
    lk(&T.mu);
    T.quit = 1;
    if (T.cons_waiting) cv_signal(&T.cv_data);
    ulk(&T.mu);
#if defined(__3DS__)
    threadJoin(g_thread, U64_MAX);
    threadFree(g_thread);
#else
    pthread_join(g_thread, NULL);
#endif
    T.running = 0;
    wii_gxthread_free(T.ring);
    T.ring = NULL;
}

const WiiGxThreadStats* wii_gxthread_stats(void) { return &S; }
