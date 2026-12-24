/* gx_probe.h - where the GPU's time goes in the scene on the screen (2026-12-23). Host-tested (test_gx_probe.c); used by gx_citro.c.
 * On the 2DS a school of fish costs 36 ms of GPU time, the model of the PC says 8. What a PICA really spends cannot be seen in Azahar. So the
 * player holds a finger on the lower screen for a second: the next pictures leave out one kind of work each, in turn with whole
 * ones, and the log gets the mean time of each kind. It flickers for some seconds; nothing else changes.
 * A picture's variant is chosen when it begins (gxp_next) and its time comes some pictures later (gxp_time). */
#ifndef GX_PROBE_H
#define GX_PROBE_H
enum { GXP_WHOLE, GXP_TINY_TEX, GXP_NO_PIXELS, GXP_NO_MODELS, GXP_ONE_TRIANGLE, GXP_NO_DRAWS, GXP_KINDS };
static const char* const gxp_name[GXP_KINDS] = { "whole", "8x8 textures", "no pixels", "without lit and animated models", "one triangle a draw", "without draws" };
#define GXP_RUN 12u                      /* pictures of one variant in a row ... */
#define GXP_SKIP 3u                      /* ... the first of them do not count (the one before is still in the GPU's caches) */
#define GXP_ROUNDS 3u
#define GXP_TOTAL (2u * (GXP_KINDS - 1u) * GXP_RUN * GXP_ROUNDS)
#define GXP_PATIENCE 30u                 /* pictures to wait for the last times (one may never come: a picture that was dropped) */
typedef struct GxProbe { unsigned at; int on; double sum[GXP_KINDS]; unsigned n[GXP_KINDS], due, waited; } GxProbe;

static inline void gxp_start(GxProbe* p)
{
    if (p->on) return;
    for (int k = 0; k < GXP_KINDS; k++) { p->sum[k] = 0; p->n[k] = 0; }
    p->at = 0; p->on = 1; p->due = 0; p->waited = 0;
}
/* the next picture: its variant in bits 0..3, bit 4: its time counts */
static inline unsigned gxp_next(GxProbe* p)
{
    if (!p->on) return 0;
    if (p->at >= GXP_TOTAL) { p->waited++; return 0; }              /* over: the last times are awaited */
    const unsigned run = p->at / GXP_RUN, pos = p->at % GXP_RUN, turn = 2u * (GXP_KINDS - 1u);
    p->at++;
    const unsigned v = run % 2u ? 1u + run % turn / 2u : (unsigned)GXP_WHOLE;       /* whole, 1, whole, 2, ... */
    if (pos < GXP_SKIP) return v;
    p->due++;
    return v | 16u;
}
/* a picture's time; v: what gxp_next gave for it */
static inline void gxp_time(GxProbe* p, unsigned v, double ms)
{
    if (!p->on || !(v & 16u) || !p->due || (v & 15u) >= GXP_KINDS) return;
    p->sum[v & 15u] += ms; p->n[v & 15u]++; p->due--;
}
/* asked once a picture. 1, once: the means are complete */
static inline int gxp_done(GxProbe* p)
{
    if (!p->on || p->at < GXP_TOTAL || (p->due && p->waited < GXP_PATIENCE)) return 0;
    p->on = 0;
    return 1;
}
static inline double gxp_mean(const GxProbe* p, int k) { return p->n[k] ? p->sum[k] / p->n[k] : 0.0; }
#endif
