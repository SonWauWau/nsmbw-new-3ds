/* wii_dvdthread.c - see wii_dvdthread.h */
#define _POSIX_C_SOURCE 200809L
#include "wii_dvdthread.h"
#include "wii_dvd.h"
#include <stdio.h>
#include <string.h>

uint64_t (*wii_dvdthread_clock)(void);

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
typedef u64 wdeadline;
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

enum { FREE = 0, WAITING, READING, DONE };
static struct {
    int mode;
    WiiDvdJob j[WII_DVD_JOBS];
    int st[WII_DVD_JOBS];          /* under mu, like everything below */
    uint64_t seq[WII_DVD_JOBS];    /* WAITING: order of the submits; DONE: order of finishing */
    uint64_t next_seq;
    unsigned open;                 /* game side only */
    int quit;
    char err[WII_DVD_JOBS][256];   /* of a failed read */
    char last_err[256];            /* game side only */
    wlock mu;
    wcond cv_job, cv_done;
    WiiDvdThreadStats s;
} D;

static uint64_t now(void) { return wii_dvdthread_clock ? wii_dvdthread_clock() : 0; }

static int pick(int state)                       /* mu held. -1 = none */
{
    int b = -1;
    for (int i = 0; i < WII_DVD_JOBS; i++) {
        if (D.st[i] != state) continue;
        if (b < 0 || (state == WAITING && D.j[i].prio != D.j[b].prio ? D.j[i].prio < D.j[b].prio : D.seq[i] < D.seq[b])) b = i;
    }
    return b;
}
static int find_block(uint32_t block) { for (int i = 0; i < WII_DVD_JOBS; i++) if (D.st[i] != FREE && D.j[i].block == block) return i; return -1; }

static void read_one(int i)                      /* mu held on entry and exit, free while reading */
{
    D.st[i] = READING;
    WiiDvdJob j = D.j[i];
    ulk(&D.mu);
    const uint64_t t0 = now();
    j.ok = wii_dvd_read(j.off, j.addr, j.len);
    char err[256]; err[0] = 0;
    if (!j.ok) snprintf(err, sizeof err, "%s", wii_dvd_error());
    const uint64_t t1 = now(), op = wii_dvd_opens(), ot = wii_dvd_open_ticks();      /* only this thread changes them */
    lk(&D.mu);
    D.j[i].ok = j.ok; memcpy(D.err[i], err, sizeof err);
    D.st[i] = DONE; D.seq[i] = D.next_seq++;
    D.s.reads++; D.s.bytes += j.len; D.s.busy_ticks += t1 - t0; D.s.opens = op; D.s.open_ticks = ot;
}

static void worker(void)
{
    lk(&D.mu);
    while (!D.quit) {
        const int i = pick(WAITING);
        if (i < 0) { cv_wait(&D.cv_job, &D.mu); continue; }
        read_one(i);
        cv_signal(&D.cv_done);
    }
    ulk(&D.mu);
}
#if defined(__3DS__)
static void thread_main(void* a) { (void)a; worker(); }
#else
static void* thread_main(void* a) { (void)a; worker(); return NULL; }
#endif

int wii_dvdthread_start(int mode, int core, int prio)
{
    if (D.mode) return -1;
    memset(&D, 0, sizeof D);
    lk_init(&D.mu); cv_init(&D.cv_job); cv_init(&D.cv_done);
    if (mode == WII_DVD_THREAD) {
#if defined(__3DS__)
        g_thread = threadCreate(thread_main, NULL, 16 * 1024, prio, core, false);
        if (!g_thread) return -1;
#else
        (void)core; (void)prio;
        if (pthread_create(&g_thread, NULL, thread_main, NULL)) return -1;
#endif
    }
    D.mode = mode;
    return 0;
}
int wii_dvdthread_mode(void) { return D.mode; }
unsigned wii_dvdthread_open(void) { return D.open; }
const char* wii_dvdthread_error(void) { return D.last_err; }

int wii_dvdthread_submit(const WiiDvdJob* j)
{
    int r = -1;
    lk(&D.mu);
    for (int i = 0; i < WII_DVD_JOBS && r; i++)
        if (D.st[i] == FREE) { D.j[i] = *j; D.j[i].ok = 0; D.st[i] = WAITING; D.seq[i] = D.next_seq++; r = 0; }
    if (!r) { if (++D.open > D.s.max_open) D.s.max_open = D.open; cv_signal(&D.cv_job); }
    ulk(&D.mu);
    return r;
}

int wii_dvdthread_wait(uint64_t ns)
{
    if (!D.open) return 0;
    int r = 1;
    lk(&D.mu);
    if (pick(DONE) < 0) {
        if (D.mode != WII_DVD_THREAD) read_one(pick(WAITING));
        else if (!ns) r = 0;
        else {
            const uint64_t t0 = now();
            const int limited = ns < 1000000000000ull;               /* anything longer: no limit */
            const wdeadline d = deadline(limited ? ns : 0);
            while (pick(DONE) < 0) {
                if (!limited) cv_wait(&D.cv_done, &D.mu);
                else if (!cv_wait_until(&D.cv_done, &D.mu, &d)) { r = pick(DONE) >= 0; break; }
            }
            D.s.waits++; D.s.wait_ticks += now() - t0;
        }
    }
    ulk(&D.mu);
    return r;
}

static void close_job(int i, WiiDvdJob* out)     /* mu held */
{
    if (out) *out = D.j[i];
    D.st[i] = FREE; D.open--;
}
int wii_dvdthread_take(WiiDvdJob* out)
{
    if (!D.open) return 0;
    lk(&D.mu);
    const int i = pick(DONE);
    if (i >= 0) { if (!D.j[i].ok) memcpy(D.last_err, D.err[i], sizeof D.last_err); close_job(i, out); }
    ulk(&D.mu);
    return i >= 0;
}

int wii_dvdthread_cancel(uint32_t block, WiiDvdJob* out)
{
    if (!D.open) return 0;
    lk(&D.mu);
    const int i = find_block(block);
    if (i >= 0) {
        while (D.st[i] == READING) cv_wait(&D.cv_done, &D.mu);
        close_job(i, out); D.s.cancelled++;
    }
    ulk(&D.mu);
    return i >= 0;
}

void wii_dvdthread_stop(void)
{
    if (D.mode == WII_DVD_THREAD) {
        lk(&D.mu);
        D.quit = 1;
        cv_signal(&D.cv_job);
        ulk(&D.mu);
#if defined(__3DS__)
        threadJoin(g_thread, U64_MAX);
        threadFree(g_thread);
#else
        pthread_join(g_thread, NULL);
#endif
    }
    for (int i = 0; i < WII_DVD_JOBS; i++) D.st[i] = FREE;
    D.open = 0;
    D.mode = WII_DVD_SYNC;
}

void wii_dvdthread_stats(WiiDvdThreadStats* out)
{
    if (!D.mode) { *out = D.s; return; }
    lk(&D.mu); *out = D.s; ulk(&D.mu);
}
