/* gx_zrange.h - depth range of the 3DS GX backend (gx_citro.c), host-testable (test_3ds_launcher.sh).
 *
 * Hardware run 5 (2026-12-14, New 2DS XL, CIA 27): the top screen stayed the clear colour (LCD dump r00300: every
 * pixel of the 320x228 picture 255,255,255) while Azahar drew the same frame (wrist-strap screen, 9 GPU-transform
 * draws) right. tools/gx_replay --xf-check on that screen (dump sp): all 36 vertices have clip z EXACTLY 0.0 (2D
 * layout, positions with x/y only: view z 0, GX ortho -> z_clip 0), i.e. on the PICA's z = 0 clip plane. Our own
 * present quad lies exactly on the other plane (z = -w) and IS shown on the 2DS. So (evidence, not documentation):
 * the hardware keeps z = -w and drops primitives lying in z = 0; Azahar keeps both.
 * Fix: every depth the backend sends is pulled inside by GX_Z_EPS: z' = (1 - 2e) z - e w, i.e. [-w, 0] -> [-(1-e)w, -e w].
 * Monotonic and the same for every path (GPU transform, CPU transform, clear quads, depth memory fills), so depth
 * order and equal-depth tests are kept; 2e of the 24-bit range is given up. --gx-z-exact turns it off (A/B).
 *
 * Reversed depth (hardware run 8, New 2DS XL, CIA 38, 2026-12-22): on the world map the round level markers and flowers
 * were torn on the 2DS, whole in Azahar. The PICA computes with 16 mantissa bits, Azahar with 23. A perspective GX depth is
 * nearly always close to 1 (far), where 16 bits are steps of 2^-17 = 128 of the 24-bit depth values, more than the
 * distance between a marker and the ground. Reproduced on the host: gx_replay --f24 1 on dump l1, copy 5958: ~19000 pixels
 * wrong with the same torn markers, 423 with the depth reversed. So the backend turns it round: z'' = -z' - w, far = 0
 * (where floats are finest), near = 1, computed on the CPU into the matrix row (in double), the depth tests mirrored
 * (gx_zfunc) and the clear values too. --gx-z-forward turns it off (A/B).
 * mode: GX_Z_IN = pulled in, GX_Z_REV = reversed. */
#ifndef GX_ZRANGE_H
#define GX_ZRANGE_H
#include <stdint.h>

#define GX_Z_EPS (1.0f / 1024.0f)        /* exact in float24 (16-bit mantissa) and float32 */
#define GX_Z_IN 1
#define GX_Z_REV 2

/* row 2 of the EFB matrix: z' = scale * z + off * w */
static inline float gx_z_scale(int mode)
{
    const float s = mode & GX_Z_IN ? 1.0f - 2.0f * GX_Z_EPS : 1.0f;
    return mode & GX_Z_REV ? -s : s;
}
static inline float gx_z_off(int mode)
{
    const float o = mode & GX_Z_IN ? -GX_Z_EPS : 0.0f;
    return mode & GX_Z_REV ? -1.0f - o : o;
}
/* a clip z with w = 1 (the backend's own quads) */
static inline float gx_zmap(float z, int mode) { return gx_z_scale(mode) * z + gx_z_off(mode); }
/* a raw 24-bit depth value as the PICA writes it (depth map scale -1, offset 0: depth = -z / w) for memory fills:
 * d' = (1 - 2e) d + e (in units of 0xFFFFFF), reversed 1 - d', rounded */
static inline uint32_t gx_zmap_raw24(uint32_t d, int mode)
{
    double v = (double)(d & 0xFFFFFFu);
    if (mode & GX_Z_IN) v = v * (1.0 - 2.0 * GX_Z_EPS) + GX_Z_EPS * 16777215.0;
    if (mode & GX_Z_REV) v = 16777215.0 - v;
    return (uint32_t)(v + 0.5);
}
/* the depth test (PICA / GX-independent PICA_* values: 4 less, 5 less or equal, 6 greater, 7 greater or equal) */
static inline unsigned gx_zfunc(unsigned f, int mode) { return (mode & GX_Z_REV) && f >= 4 ? f ^ 2u : f; }
#endif
