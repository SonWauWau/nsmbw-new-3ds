/* gx_efbwin.h - the picture's render target as a texture without unused memory (gx_citro.c; test_gx_efbwin.c; 2026-12-23).
 *
 * The EFB is drawn into 512 x 264 pixels. A texture's sides are powers of two, so up to CIA 44 the target was a 512 x 512 texture: 248 of
 * its rows, twice 496 KB of VRAM (colour and depth), were never written. World 2 needs four full-screen copies a frame for the heat haze:
 * they did not fit, "copy failed" twice a frame, and every failure made the next frame wait until the GPU had finished the last one
 * (2DS log of CIA 44, 2-1: 364 of 364 frames; 36 pictures a second).
 * Now the target has 264 rows and is read through two textures of 256 rows inside its memory: rows 0-255 and rows 8-263 (row 0 at the
 * bottom, as the viewport counts; a texture's t = 0 is the end of its memory, and the target's row 0 lies there too). */
#ifndef GX_EFBWIN_H
#define GX_EFBWIN_H

#define GXW_ROWS 256

typedef struct { int first; float lo, hi; } GxWin;      /* rows lo..hi of the target through the texture that starts at row first */

/* rows lo..hi (0 <= lo < hi <= pix_h) of a target of pix_h rows: the parts to draw (1 or 2). The linear filter reads half a row beyond. */
static inline int gxw_parts(int pix_h, float lo, float hi, GxWin out[2])
{
    const int top = pix_h - GXW_ROWS;
    if (top <= 0 || hi <= GXW_ROWS - 1) { out[0].first = 0; out[0].lo = lo; out[0].hi = hi; return 1; }
    if (lo >= top + 1) { out[0].first = top; out[0].lo = lo; out[0].hi = hi; return 1; }
    const float mid = (float)(pix_h / 2);                 /* both textures have it, with rows to spare */
    out[0].first = 0; out[0].lo = lo; out[0].hi = mid;
    out[1].first = top; out[1].lo = mid; out[1].hi = hi;
    return 2;
}
/* the texture coordinate t of target row v (rows: the texture's) */
static inline float gxw_t(float v, int first, int rows) { return (v - (float)first) / (float)rows; }
/* bytes from the target's memory to the texture that starts at row first: the last row is at the start */
static inline unsigned gxw_offset(int pix_h, int first, int rows, unsigned row_bytes) { return (unsigned)(pix_h - rows - first) * row_bytes; }
#endif
