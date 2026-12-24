/* wii_logfile.c - see wii_logfile.h */
#define _POSIX_C_SOURCE 200809L
#include "wii_logfile.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

unsigned wii_logfile_test_ms;

#if defined(__3DS__)
#  include <3ds.h>
typedef LightLock wlock;
typedef CondVar   wcond;
static void lk_init(wlock* l) { LightLock_Init(l); }
static void lk(wlock* l) { LightLock_Lock(l); }
static void ulk(wlock* l) { LightLock_Unlock(l); }
static void cv_init(wcond* c) { CondVar_Init(c); }
static void cv_wake(wcond* c) { CondVar_Broadcast(c); }
static double now_ms(void) { return (double)svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000.0); }
static void cv_wait_ms(wcond* c, wlock* l, double ms) { CondVar_WaitTimeout(c, l, (s64)(ms * 1e6) + 1); }
static void nap(unsigned ms) { svcSleepThread((s64)ms * 1000000); }
static Thread g_thread;
#else
#  include <pthread.h>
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
static void cv_wake(wcond* c) { pthread_cond_broadcast(c); }
static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
static void cv_wait_ms(wcond* c, wlock* l, double ms)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    const uint64_t ns = (uint64_t)t.tv_nsec + (uint64_t)(ms * 1e6) + 1;
    t.tv_sec += (time_t)(ns / 1000000000ull); t.tv_nsec = (long)(ns % 1000000000ull);
    pthread_cond_timedwait(c, l, &t);
}
static void nap(unsigned ms) { struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000 }; nanosleep(&t, NULL); }
static pthread_t g_thread;
#endif

#define EVERY_MS 1000.0                      /* text is at most that old when it goes to the card */
#define FULL_MS 2000.0                       /* a put waits that long for room, then the text is lost */

uint32_t wii_logplace_next(WiiLogPlace* p, uint32_t want, uint32_t* n)
{
    if (p->pos >= p->size) { p->pos = p->head; p->rounds++; }
    const uint32_t at = p->pos, room = p->size - at;
    *n = want < room ? want : room;
    p->pos += *n;
    return at;
}

static struct {
    int fd, on, quit;
    char* b; uint32_t cap, tail, used;       /* the ring: used bytes from tail on (under mu) */
    uint64_t in, out;                        /* bytes put / in the file */
    uint64_t want;                           /* sync: out has to reach it */
    WiiLogPlace at;                          /* the thread's */
    wlock mu; wcond cv_work, cv_done;
    WiiLogfileStats s;
} L;

static void write_at(uint32_t at, const char* p, uint32_t n)
{
    if (lseek(L.fd, (off_t)at, SEEK_SET) != (off_t)at) return;
    while (n) { const ssize_t k = write(L.fd, p, n); if (k <= 0) return; p += k; n -= (uint32_t)k; }
}

static void worker(void)
{
    double last = now_ms();
    lk(&L.mu);
    for (;;) {
        const double left = last + EVERY_MS - now_ms();
        if (!L.quit && L.want <= L.out && L.used < L.cap / 4 && left > 0) { cv_wait_ms(&L.cv_work, &L.mu, left); continue; }
        if (!L.used) { if (L.quit) break; last = now_ms(); cv_wake(&L.cv_done); continue; }
        /* what is there now; the program goes on filling the ring */
        uint32_t n = L.used, tail = L.tail;
        ulk(&L.mu);
        const double t0 = now_ms();
        for (uint32_t left_n = n; left_n;) {
            uint32_t k = L.cap - tail < left_n ? L.cap - tail : left_n;
            const uint32_t at = wii_logplace_next(&L.at, k, &k);
            write_at(at, L.b + tail, k);
            tail = (tail + k) % L.cap; left_n -= k;
        }
        const uint32_t m = (uint32_t)sizeof WII_LOGFILE_MARK - 1;
        if (L.at.rounds && L.at.pos + m <= L.at.size) write_at(L.at.pos, WII_LOGFILE_MARK, m);
        fsync(L.fd);
        if (wii_logfile_test_ms) nap(wii_logfile_test_ms);
        last = now_ms();
        lk(&L.mu);
        L.tail = tail; L.used -= n; L.out += n;
        L.s.writes++; L.s.sum_ms += last - t0; if (last - t0 > L.s.max_ms) L.s.max_ms = last - t0;
        L.s.rounds = L.at.rounds;
        cv_wake(&L.cv_done);
    }
    ulk(&L.mu);
}
#if defined(__3DS__)
static void worker_main(void* a) { (void)a; worker(); }
#else
static void* worker_main(void* a) { (void)a; worker(); return NULL; }
#endif

int wii_logfile_open(const char* path, uint32_t bytes, uint32_t head, uint32_t ring)
{
    if (L.on) return -1;
    const double t0 = now_ms();
    memset(&L, 0, sizeof L);
    L.fd = open(path, O_RDWR | O_CREAT, 0666);
    if (L.fd < 0) return -2;
    off_t len = lseek(L.fd, 0, SEEK_END);
    if (len > (off_t)WII_LOGFILE_MOST && !ftruncate(L.fd, (off_t)WII_LOGFILE_MOST)) len = (off_t)WII_LOGFILE_MOST;
    if (len < (off_t)bytes) {                /* once: the card's free space is looked for here, before the game runs */
        L.s.grown = bytes - (uint32_t)(len < 0 ? 0 : len);
        if (ftruncate(L.fd, (off_t)bytes)) { close(L.fd); return -3; }
        len = (off_t)bytes;
    }
    L.at.size = L.s.size = (uint32_t)len; L.at.head = head < L.at.size / 2 ? head : L.at.size / 2;
    L.b = malloc(ring); L.cap = ring;
    if (!L.b) { close(L.fd); return -4; }
    memset(L.b, '\n', ring);
    for (uint32_t at = 0; at < L.at.size; at += ring) write_at(at, L.b, L.at.size - at < ring ? L.at.size - at : ring);
    fsync(L.fd);
    lk_init(&L.mu); cv_init(&L.cv_work); cv_init(&L.cv_done);
#if defined(__3DS__)
    static const int cores[] = { 1, 2, 0 };  /* 1: the system's core (main.c asked for 30 % of it); it mostly waits for the card */
    for (int i = 0; i < 3 && !g_thread; i++) g_thread = threadCreate(worker_main, NULL, 8 * 1024, 0x3A, cores[i], false);
    const int bad = !g_thread;
#else
    const int bad = pthread_create(&g_thread, NULL, worker_main, NULL) != 0;
#endif
    if (bad) { free(L.b); close(L.fd); return -5; }
    L.s.open_ms = now_ms() - t0;
    L.on = 1;
    return 0;
}

void wii_logfile_put(const char* p, size_t n)
{
    if (!L.on) return;
    lk(&L.mu);
    double waited = -1;
    while (n) {
        const uint32_t part = n < L.cap ? (uint32_t)n : L.cap;       /* in one piece: another thread's text must not get in between */
        if (L.cap - L.used < part) {         /* rare: the ring holds far more than a second of text */
            if (waited < 0) { waited = now_ms(); L.s.waits++; }
            if (now_ms() - waited > FULL_MS) { L.s.lost += n; break; }
            cv_wake(&L.cv_work); cv_wait_ms(&L.cv_done, &L.mu, 50);
            continue;
        }
        const uint32_t at = (L.tail + L.used) % L.cap, k = part < L.cap - at ? part : L.cap - at;
        memcpy(L.b + at, p, k); memcpy(L.b, p + k, part - k);
        p += part; n -= part; L.used += part; L.in += part; L.s.bytes += part;
    }
    if (L.used >= L.cap / 4) cv_wake(&L.cv_work);
    ulk(&L.mu);
}

int wii_logfile_sync(unsigned ms)
{
    if (!L.on) return -1;
    const double end = now_ms() + ms;
    lk(&L.mu);
    const uint64_t to = L.in;
    if (L.want < to) L.want = to;
    cv_wake(&L.cv_work);
    while (L.out < to && now_ms() < end) cv_wait_ms(&L.cv_done, &L.mu, 20);
    const int r = L.out >= to ? 0 : -1;
    ulk(&L.mu);
    return r;
}

void wii_logfile_close(void)
{
    if (!L.on) return;
    lk(&L.mu); L.quit = 1; cv_wake(&L.cv_work); ulk(&L.mu);
#if defined(__3DS__)
    threadJoin(g_thread, U64_MAX); threadFree(g_thread); g_thread = NULL;
#else
    pthread_join(g_thread, NULL);
#endif
    L.on = 0;
    close(L.fd); free(L.b);
}

const WiiLogfileStats* wii_logfile_stats(void) { return &L.s; }
