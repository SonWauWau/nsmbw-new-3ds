/* wii_drawskip.h - when the game leaves out the drawing of a picture (2026-12-23). Pure, host-tested (test_wii_drawskip.c).
 * The game's main loop (800E4E40) draws and then does its logic, once a retrace; its own branch leaves out drawing and logic together in some states. On the
 * 2DS a full scene takes longer than a retrace: up to CIA 43 everything went on in slow motion, and since the GPU was behind as well, much of
 * what the CPU had drawn (40 % of its work) was never shown. Now the drawing is left out when the game is late, never twice in a row: the
 * pacer (wii_irq.h) hands out the retraces that are overdue at once, so the game's clock catches up.
 *   late_ns  how long ago the retrace this picture belongs to was due
 *   count    the retrace counter: a gap (loading, another scene) or a new scene starts anew: the first pictures are always drawn */
#ifndef WII_DRAWSKIP_H
#define WII_DRAWSKIP_H
#include <stdint.h>
#define WII_DRAWSKIP_STEADY 30u          /* pictures drawn before the first one may be left out */
#define WII_DRAWSKIP_GAP 8u              /* retraces between two calls: more is another scene */
typedef struct WiiDrawSkip { uint32_t last, scene, drawn; int skipped; unsigned long long n_skipped, n_drawn; } WiiDrawSkip;
static inline int wii_drawskip(WiiDrawSkip* s, uint32_t count, uint32_t scene, int64_t late_ns, uint64_t period_ns, int every_other)
{
    if (count - s->last > WII_DRAWSKIP_GAP || scene != s->scene) s->drawn = 0;
    s->last = count; s->scene = scene;
    const int late = every_other || late_ns > (int64_t)(period_ns / 2);
    if (late && !s->skipped && s->drawn >= WII_DRAWSKIP_STEADY) { s->skipped = 1; s->n_skipped++; return 1; }
    s->skipped = 0; s->n_drawn++;
    if (s->drawn < WII_DRAWSKIP_STEADY) s->drawn++;
    return 0;
}
#endif
