/* gx_stream.h - two decisions of gx_citro.c about time, pure so that the host can test them (test_gx_stream.c, with a model
 * of the game's thread, the GX thread and the GPU made from the numbers of hardware run 8, 2026-12-22).
 *
 * 1. When the GPU gets a part of the frame. Up to CIA 38 it got the whole frame at its end, so the GX thread's work (7.9 ms on
 *    the world map at 804 MHz) and the GPU's came one after the other. Now the GX thread hands over command lists while it still
 *    decodes: a frame takes as long as the longer of the two.
 * 2. Whether a frame is drawn at all. Up to CIA 38 the GX thread waited up to 25 ms for the GPU whatever the game's clock said:
 *    the game itself ran at 84 % of its speed on the world map (50 retraces a second). Now it waits only as long as the game
 *    has time left: a slow scene loses pictures, not speed. */
#ifndef GX_STREAM_H
#define GX_STREAM_H

#define GX_SPLIT_FIRST 24                 /* draws before the first list of a frame */
#define GX_SPLIT_IDLE 32                  /* ... before the next one while the GPU has nothing to do */
#define GX_SPLIT_BUSY 128                 /* ... while it still has work: the list waits in the queue */
#define GX_SPLIT_MAX 12                   /* lists a frame at most (citro3d's queue holds 32 entries; each costs core 0 an interrupt) */

/* draws: GPU draws since the last list, lists: handed over in this frame, idle: the GPU has finished all of them.
 * test: main.c's start-up test, whose screen has few draws */
static inline int gx_split_due(unsigned draws, unsigned lists, int idle, int test)
{
    if (lists >= GX_SPLIT_MAX) return 0;
    if (test) return draws >= 2;
    return draws >= (lists == 0 ? GX_SPLIT_FIRST : idle ? GX_SPLIT_IDLE : GX_SPLIT_BUSY);
}

#define GX_LATE_WAIT 8.0                  /* ms behind the next retrace up to which the GX thread waits for the GPU */
#define GX_LATE_DRAW 20.0                 /* ms behind from which every other frame is left out even if the GPU is free */
#define GX_MUST_WAIT 300.0                /* ms: the frame must be drawn (wii_gx.h wii_gx_must_draw), however long the GPU takes */
#define GX_LATE_HELD 2.0                  /* ... but only if the game waited longer than that (ms) for the GX thread in its last frame:
                                             otherwise leaving pictures out does not make the game faster */

/* A frame begins. late: ms the game is behind its next retrace (negative: that much time is left), busy: the GPU still works on
 * the last drawn frame, left: ms it probably still needs (< 0: unknown), held: ms the game waited for the GX thread since the
 * last frame began, row: frames left out in a row, cap: the longest wait (ms; <= 0: never wait).
 * Returns how long to wait for the GPU at most (0: draw at once), < 0: leave the frame out. */
static inline double gx_frame_wait(double late, int busy, double left, double held, unsigned row, double cap)
{
    if (!busy) return late > GX_LATE_DRAW && held > GX_LATE_HELD && !row ? -1.0 : 0.0;
    const double room = GX_LATE_WAIT - late, w = room < cap ? room : cap;
    if (w <= 0 || left > w) return -1.0;
    return w;
}
#endif
