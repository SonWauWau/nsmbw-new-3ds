/* frame_log.h - the longest frames of the last seconds and what was going on in them, pure (test_frame_log.c). 2026-12-23: means over
 * 600 frames hide a single long one, and a single long one is what a player sees. The game's thread adds one entry a retrace (cheap),
 * the report thread prints them. Two halves: one is filled while the other is read. */
#ifndef FRAME_LOG_H
#define FRAME_LOG_H
#include <stdint.h>
#include <string.h>
#define FRAME_WORST 4u
typedef struct FrameRec {
    uint32_t count;                       /* retrace that ended it */
    float ms;                             /* since the retrace before */
    float logic, wait, copy, gx, disc;    /* ms: game's code until GXDrawDone / waiting for the GX thread / copy + retrace; GX thread busy; waiting for the disc */
    float begin, texms;                   /* of the GX thread: beginning a frame (waiting for the GPU), textures */
    uint32_t drains, draws, verts, fresh, copies, baked, redone;     /* GPU queue started anew; GX draws, vertices, of them not from the vertex cache; EFB copies made; indirect stages baked; left-out frames drawn after all */
    uint32_t tex, runs, targets, left;    /* textures decoded, runs converted, copy targets made, pictures left out */
} FrameRec;
typedef struct FrameHalf { FrameRec worst[FRAME_WORST]; uint32_t n, over[4]; } FrameHalf;      /* over: longer than 17.5 / 20 / 25 / 34 ms */
typedef struct FrameLog { FrameHalf h[2]; volatile uint32_t cur; } FrameLog;
static inline void frame_log_add(FrameLog* l, const FrameRec* r)
{
    static const float lim[4] = {17.5f, 20.0f, 25.0f, 34.0f};
    FrameHalf* const h = &l->h[l->cur & 1u];
    h->n++;
    for (int i = 0; i < 4 && r->ms > lim[i]; i++) h->over[i]++;
    if (r->ms <= h->worst[FRAME_WORST - 1].ms) return;
    unsigned k = FRAME_WORST - 1;
    for (; k && h->worst[k - 1].ms < r->ms; k--) h->worst[k] = h->worst[k - 1];
    h->worst[k] = *r;
}
/* the game's thread, before it asks for a report: the half filled so far (it stays as it is until the next call) */
static inline const FrameHalf* frame_log_turn(FrameLog* l)
{
    const uint32_t was = l->cur & 1u;
    memset(&l->h[was ^ 1u], 0, sizeof l->h[0]);
    l->cur = was ^ 1u;
    return &l->h[was];
}
#endif
