/* gx_show.h - which picture is on the top screen at which refresh, pure so that the host can test it (test_gx_show.c, a model of the
 * game, the GPU and the screen). 2026-12-23, wauwau: "fix micro stutters".
 *
 * Up to CIA 42 there were two screen buffers and a picture was handed to the screen the moment it was finished. The game made 59.94
 * pictures a second (the Wii's rate), the screen shows 59.83. So the moment a picture was finished slid through the refresh once in 9
 * seconds, and while it was near its edge every little difference between two frames made one picture stay twice and the next one
 * replace another that nobody saw; the GPU could even write into the buffer that was on the screen.
 *
 * Now: (1) the game's retrace follows the screen (gxs_period). (2) There are GXS_BUFS buffers. One picture a refresh is handed over;
 * one that is finished earlier waits for the next. After a late frame the pictures stay one refresh behind: the next late one has that
 * time to spare. (3) The time they wait is kept at what the scene needs: the game's clock is up to GXS_TRIM faster or slower. */
#ifndef GX_SHOW_H
#define GX_SHOW_H
#include <stdint.h>

#define GXS_BUFS 5u                       /* on the screen 1, handed over 1, waiting 1, the GPU's 2 */
#define GXS_WAIT_MAX 1u                   /* pictures that wait behind the one handed over; more: the oldest is not shown */
#define GXS_TRIM 0.004                    /* the game's clock: at most that part faster / slower than the screen */
#define GXS_SLACK 2.5                     /* ms the latest picture of a second should be finished before its refresh */
#define GXS_WINDOW 60u                    /* pictures */
#define GXS_FORGET 0.5                    /* ms the shortest wait may seem to grow from one window to the next */
enum { GXS_FREE, GXS_SENT, GXS_WAITING, GXS_HANDED, GXS_SHOWN };
typedef struct GxShow {
    uint8_t st[GXS_BUFS];
    uint8_t sent[GXS_BUFS], n_sent;       /* the GPU's, oldest first */
    uint8_t wait[GXS_BUFS], n_wait;       /* finished, oldest first */
    uint8_t next;                         /* free buffers are taken in turn: one that has just left the screen comes last */
    int8_t handed, shown, newest;         /* buffer or -1; newest: finished last */
    double ready[GXS_BUFS];               /* ms, when it was finished */
    double least, slack; unsigned n;      /* this window's shortest wait before a refresh; the last window's (< 0: none yet) */
    unsigned held;                        /* refreshes since the picture on the screen came */
    /* since the start: pictures by the number of refreshes they stayed (1, 2, 3, more), never shown */
    uint32_t stay[4], unseen;
} GxShow;

static inline void gxs_init(GxShow* s)
{
    const GxShow z = {.handed = -1, .shown = -1, .newest = -1, .least = 1e9, .slack = -1};
    *s = z;
}
static inline uint8_t gxs_pop(uint8_t* q, uint8_t* n)
{
    const uint8_t b = q[0];
    for (unsigned i = 1; i < *n; i++) q[i - 1] = q[i];
    --*n;
    return b;
}
/* the GX thread sends a picture: the buffer the GPU will put it into. -1: none (never with at most two pictures on their way) */
static inline int gxs_take(GxShow* s)
{
    int b = -1;
    for (unsigned i = 0; i < GXS_BUFS && b < 0; i++) {
        const unsigned k = (s->next + i) % GXS_BUFS;
        if (s->st[k] == GXS_FREE) b = (int)k;
    }
    if (b < 0) {
        if (!s->n_wait) return -1;
        b = gxs_pop(s->wait, &s->n_wait); s->unseen++;
    }
    s->next = (uint8_t)((b + 1) % (int)GXS_BUFS);
    s->st[b] = GXS_SENT; s->sent[s->n_sent++] = (uint8_t)b;
    return b;
}
/* the oldest picture sent is in its buffer. Returns the buffer to hand to the screen now, -1: it waits */
static inline int gxs_ready(GxShow* s, double now)
{
    if (!s->n_sent) return -1;
    const uint8_t b = gxs_pop(s->sent, &s->n_sent);
    s->ready[b] = now; s->newest = (int8_t)b;
    if (s->handed < 0) { s->st[b] = GXS_HANDED; s->handed = (int8_t)b; return b; }
    s->st[b] = GXS_WAITING; s->wait[s->n_wait++] = b;
    if (s->n_wait > GXS_WAIT_MAX) { s->st[gxs_pop(s->wait, &s->n_wait)] = GXS_FREE; s->unseen++; }
    return -1;
}
/* a refresh has begun. pending: the screen has not taken the buffer handed over yet (it came too late for this refresh).
 * Returns the buffer to hand over for the next one, -1: none */
static inline int gxs_refresh(GxShow* s, double now, int pending)
{
    s->held++;
    if (s->handed >= 0 && !pending) {
        const double w = now - s->ready[s->handed];
        if (w < s->least) s->least = w;
        if (s->shown >= 0) {
            s->st[s->shown] = GXS_FREE;
            s->stay[s->held <= 3 ? s->held - 1u : 3u]++;
            if (s->held > 1) s->least = 0;       /* it was late: there was no time to spare */
        }
        s->st[s->handed] = GXS_SHOWN; s->shown = s->handed; s->handed = -1; s->held = 0;
        if (++s->n >= GXS_WINDOW) {              /* a late picture is remembered for a while: where one was, more will come */
            s->slack = s->slack >= 0 && s->least > s->slack + GXS_FORGET ? s->slack + GXS_FORGET : s->least;
            s->least = 1e9; s->n = 0;
        }
    }
    if (s->handed >= 0 || !s->n_wait) return -1;
    s->handed = (int8_t)gxs_pop(s->wait, &s->n_wait); s->st[s->handed] = GXS_HANDED;
    return s->handed;
}
/* the game's retrace period for the screen's (same unit): a little shorter when pictures come close to their refresh, a little longer
 * when they wait for nothing */
static inline double gxs_period(const GxShow* s, double screen)
{
    if (s->slack < 0) return screen;
    double k = (s->slack - GXS_SLACK) / 1000.0;          /* 1 ms too long: 0.1 % slower */
    if (k > -0.0005 && k < 0.0010) k = 0;                /* good enough: exactly the screen's */
    if (k > GXS_TRIM) k = GXS_TRIM;
    if (k < -GXS_TRIM) k = -GXS_TRIM;
    return screen * (1.0 + k);
}

/* the screen's period from the times of its refreshes (ns): over some seconds, a missed one counts as two. 0: not known yet */
typedef struct GxsClock { uint64_t first, last; uint32_t n; double period; } GxsClock;
#define GXS_NOMINAL_NS 16713681.0         /* 59.831 Hz */
static inline void gxs_clock(GxsClock* c, uint64_t now)
{
    if (!c->first || now <= c->last || now - c->last > 200000000ull) { c->first = c->last = now; c->n = 0; return; }
    const uint32_t k = (uint32_t)((double)(now - c->last) / GXS_NOMINAL_NS + 0.5);
    if (!k) return;                       /* the callback was late and this one is not */
    c->n += k; c->last = now;
    if (c->n < 240) return;
    const double p = (double)(now - c->first) / c->n;
    if (p > GXS_NOMINAL_NS * 0.995 && p < GXS_NOMINAL_NS * 1.005) c->period = p;
    if (c->n >= 3600) { c->first = now; c->n = 0; }
}
#endif
