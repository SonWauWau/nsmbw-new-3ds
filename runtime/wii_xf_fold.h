/* wii_xf_fold.h - the short paths of gx_xf.v.pica (bool b_fast): one GX draw's matrices, scales, colour and texgen chain put
 * together on the CPU into 12 or 15 vectors, so the vertex shader needs 15 / 25 / 35 instructions a vertex instead of ~95.
 *
 * Why (hardware run 8, New 2DS XL, CIA 38, 2026-12-22): the GPU needed 46 ms a frame on the world map (76600 vertices, 7.3 M
 * shader instructions) and ~29 ms in 1-1; fitted over the scenes of that run ~0.29 us a vertex and ~9.8 ns a pixel.
 *
 * What the shader computes (i0 = position, i1 = colour, i2.. = texgen sources, as stored; w of the sources is taken as 1):
 *   colour = i1 * c4 + c5, texcoord u = (c[6 + 2u] . (S, 1), c[7 + 2u] . (S, 1)) with S = i[2 + u] or the normal N, and
 * WII_XF_FAST    position = c0..c3 . (i0, 1); every S = i[2 + u]. For draws with one matrix for all vertices. Normalised
 *                normals (light maps) only under a rotation times one scale and with normals of length 1 (WiiGxXf nrm_unit):
 *                then the length is the scale; the normals' own rounding (~1 % for 8-bit ones) stays in.
 * WII_XF_NORMAL  the same, and N = normalised c12..c14 . (normal, 1) for the units in `norm`: any other normal matrix
 *                (the world map's pieces are stretched up to 25 % along one axis).
 * WII_XF_SKIN    the matrix rows per vertex (animated characters): view = xfm[row] . (i0 * c12, 1), position = c0..c3 . (view, 1),
 *                N = normalised xfm[its row] . (normal * c13, 1); c14 picks the row out of the vertex's three.
 * All need: a colour that is linear in the vertex colour (its rounding to whole steps after the product is left out: at most
 * half a step of 255), and q of every texcoord the same for all vertices (no projected textures). The units that normalise
 * must read the same normals through the same matrix (WiiGxXf nrm_same). Else WII_XF_GENERAL: the general path.
 */
#ifndef WII_XF_FOLD_H
#define WII_XF_FOLD_H
#include "wii_gx.h"
#ifdef __cplusplus
extern "C" {
#endif

#define WII_XF_FOLD 15u              /* the most vectors, from loc.proj on */
#define WII_XF_FOLD_ORTHO 2e-3f      /* how far from a rotation x scale a normal matrix of WII_XF_FAST may be (relative) */
enum { WII_XF_GENERAL, WII_XF_FAST, WII_XF_NORMAL, WII_XF_SKIN };
typedef struct WiiXfFold {
    int kind;                        /* WII_XF_* */
    unsigned n;                      /* vectors in use: 12, 15 */
    unsigned norm;                   /* bit u: unit u takes the normal N (shader input v6, wii_xf_layout_fold) */
    float c[WII_XF_FOLD][4];
} WiiXfFold;

/* f for x drawn with clip (row-major, view space -> the render target's clip space: the backend's matrix times
 * x->view_clip); returns f->kind. WII_XF_GENERAL: this draw needs the general path (the rest of f undefined). */
int wii_xf_fold(const WiiGxXf* x, const float clip[4][4], WiiXfFold* f);
/* the shader's bools for f (b: what they are now; the ones this path does not read stay as they are) */
uint16_t wii_xf_fold_bools(const WiiXfFold* f, const WiiGxXfLoc* loc, uint16_t b);
/* why the last one was refused / took more than WII_XF_FAST: matrix rows per vertex in a way the shader does not do, colour x
 * colour, an odd source, normals that differ between the units, q per vertex */
extern int wii_xf_fold_why;
enum { WII_XF_WHY_NONE, WII_XF_WHY_ROWS, WII_XF_WHY_COLOUR, WII_XF_WHY_SOURCE, WII_XF_WHY_NORMALS, WII_XF_WHY_Q, WII_XF_WHY_N };

/* 1: every corner of the box (of raw positions, min x y z, max x y z) is outside the same side of the clip volume
 * -w <= x, y <= w, -w <= z <= 0, so nothing of the draw is visible. c: the position rows of WII_XF_FAST / WII_XF_NORMAL. */
int wii_xf_box_outside(const float c[4][4], const float box[6]);

#ifdef __cplusplus
}
#endif
#endif
