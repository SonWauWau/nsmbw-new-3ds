/* gx_frames.h - pictures the GPU has not finished yet, pure so that the host can test it (test_gx_frames.c).
 *
 * Up to CIA 39 a frame began when the GPU had finished the last one (citro3d has one command buffer). On the 2DS the GPU then waited
 * for the GX thread at every frame's start and the GX thread for the GPU at every frame's end: 43 pictures a second where the GPU
 * needed 14 ms and the GX thread 12 ms for one (hardware run 9). Now a frame may begin while the GPU still draws the one before it:
 * each of the two has its own vertices, indices and commands ("slot"), and one of the two screen buffers.
 *
 * The GX thread sends pictures (gxf_send), the interrupt thread shows them in the order they were sent, each when the transfer to
 * its screen buffer has been done (gxf_show). Shown = finished: nothing the GPU does for it is left. */
#ifndef GX_FRAMES_H
#define GX_FRAMES_H
#include <stdint.h>

#define GXF_RING 4u                       /* more than ever wait */
typedef struct GxFrames {
    volatile uint32_t sent, shown;        /* pictures since the start: written by the GX thread / by the interrupt thread */
    volatile uint32_t at[GXF_RING];       /* the queue has done this many commands when picture n (n % GXF_RING) is on its buffer */
} GxFrames;

/* the frames the GPU has not finished */
static inline uint32_t gxf_waiting(const GxFrames* f) { return f->sent - __atomic_load_n(&f->shown, __ATOMIC_ACQUIRE); }
/* GX thread, before it queues the transfer: that will be the queue's command number `at`. Returns the picture's number */
static inline uint32_t gxf_send(GxFrames* f, uint32_t at)
{
    const uint32_t n = f->sent;
    f->at[n % GXF_RING] = at;
    __atomic_store_n(&f->sent, n + 1u, __ATOMIC_RELEASE);
    return n;
}
/* interrupt thread, after the queue has done `done` commands: 1 if the next picture is ready (then its number in *n), it must be shown
 * now; call again until 0 */
static inline int gxf_show(GxFrames* f, uint32_t done, uint32_t* n)
{
    const uint32_t k = f->shown;
    if (k == __atomic_load_n(&f->sent, __ATOMIC_ACQUIRE) || done < f->at[k % GXF_RING]) return 0;
    *n = k;
    return 1;
}
static inline void gxf_shown(GxFrames* f) { __atomic_store_n(&f->shown, f->shown + 1u, __ATOMIC_RELEASE); }
/* the slot / the screen buffer of the picture that is sent next. They take turns: with at most one other picture waiting it is
 * neither what the GPU still reads nor what is on the screen or about to be */
static inline unsigned gxf_slot(const GxFrames* f) { return f->sent & 1u; }

/* ms the oldest waiting picture probably still needs: it began when the one before it was finished or, if later, with its first
 * command list; est: what the last one took from there */
static inline double gxf_left(double since_first, double since_last_done, double est, unsigned before)
{
    const double run = since_first < since_last_done ? since_first : since_last_done, left = est * (1.0 + before) - run;
    return left > 0 ? left : 0;
}
#endif
