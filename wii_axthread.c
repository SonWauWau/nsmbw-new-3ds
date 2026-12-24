/* wii_axthread.c - see wii_axthread.h */
#include "wii_axthread.h"
#include "wii_ax.h"
#include <string.h>

uint64_t (*wii_axthread_clock)(void);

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
static Thread g_thread;
#else
#  include <pthread.h>
typedef pthread_mutex_t wlock;
typedef pthread_cond_t  wcond;
static void lk_init(wlock* l) { pthread_mutex_init(l, NULL); }
static void lk(wlock* l) { pthread_mutex_lock(l); }
static void ulk(wlock* l) { pthread_mutex_unlock(l); }
static void cv_init(wcond* c) { pthread_cond_init(c, NULL); }
static void cv_wait(wcond* c, wlock* l) { pthread_cond_wait(c, l); }
static void cv_signal(wcond* c) { pthread_cond_signal(c); }
static pthread_t g_thread;
#endif

static struct {
    int mode;
    int open;                  /* game side only: a list was submitted and not waited for */
    uint32_t addr, size;       /* the open list */
    int result;                /* written by whoever runs the list */
    char err[160];
    wlock mu;
    wcond cv_job, cv_done;
    int job, done, quit;       /* under mu */
} A;
static WiiAxThreadStats S;

static uint64_t now(void) { return wii_axthread_clock ? wii_axthread_clock() : 0; }
static int run(void) { return wii_ax_process_list(A.addr, A.size, A.err, sizeof A.err) < 0 ? -1 : 0; }

static void worker(void)
{
    lk(&A.mu);
    for (;;) {
        while (!A.job && !A.quit) cv_wait(&A.cv_job, &A.mu);
        if (!A.job) break;
        A.job = 0;
        ulk(&A.mu);
        const uint64_t t0 = now();
        A.result = run();
        S.busy_ticks += now() - t0;
        lk(&A.mu);
        A.done = 1;
        cv_signal(&A.cv_done);
    }
    ulk(&A.mu);
}
#if defined(__3DS__)
static void thread_main(void* a) { (void)a; worker(); }
#else
static void* thread_main(void* a) { (void)a; worker(); return NULL; }
#endif

int wii_axthread_start(int mode, int core, int prio)
{
    if (A.mode) return -1;
    memset(&A, 0, sizeof A);
    memset(&S, 0, sizeof S);
    if (mode == WII_AX_THREAD) {
        lk_init(&A.mu); cv_init(&A.cv_job); cv_init(&A.cv_done);
#if defined(__3DS__)
        g_thread = threadCreate(thread_main, NULL, 16 * 1024, prio, core, false);
        if (!g_thread) return -1;
#else
        (void)core; (void)prio;
        if (pthread_create(&g_thread, NULL, thread_main, NULL)) return -1;
#endif
    }
    A.mode = mode;
    return 0;
}

int wii_axthread_mode(void) { return A.mode; }
const char* wii_axthread_error(void) { return A.err; }
const WiiAxThreadStats* wii_axthread_stats(void) { return &S; }

int wii_axthread_wait(void)
{
    if (!A.open) return 0;
    A.open = 0;
    if (A.mode == WII_AX_LATE) return run();
    lk(&A.mu);
    if (!A.done) {
        const uint64_t t0 = now();
        while (!A.done) cv_wait(&A.cv_done, &A.mu);
        S.waits++;
        S.wait_ticks += now() - t0;
    }
    ulk(&A.mu);
    return A.result;
}

int wii_axthread_submit(uint32_t addr, uint32_t size)
{
    if (wii_axthread_wait() < 0) return -1;
    A.addr = addr; A.size = size;
    S.lists++;
    if (A.mode == WII_AX_SYNC) return run();
    A.open = 1;
    if (A.mode == WII_AX_LATE) return 0;
    lk(&A.mu);
    A.done = 0; A.job = 1;
    cv_signal(&A.cv_job);
    ulk(&A.mu);
    return 0;
}

void wii_axthread_stop(void)
{
    if (A.mode == WII_AX_THREAD) {
        wii_axthread_wait();
        lk(&A.mu);
        A.quit = 1;
        cv_signal(&A.cv_job);
        ulk(&A.mu);
#if defined(__3DS__)
        threadJoin(g_thread, U64_MAX);
        threadFree(g_thread);
#else
        pthread_join(g_thread, NULL);
#endif
    } else wii_axthread_wait();
    A.mode = WII_AX_SYNC;
}
