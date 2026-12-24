/* wii_xf_layout.h - vertex input layouts for the GPU-transform draws of gx_citro.c (gx_xf.v.pica, xf mode).
 *
 * Hardware run 6 (New 2DS XL, 2026-12-14): every GPU-transform draw with a texture drew nothing; the CPU path drew the
 * same frames right; Azahar draws both. Which part the hardware takes differently is not known yet. wii_gx.c hands
 * over one array per input (WiiGxXf in[]: PICA format, 16-byte aligned, stride a multiple of 4) and fixed values for
 * the inputs without an array. The layouts here feed the same values to the shader in different ways; gx_citro.c's
 * start-up test (main.c, strap screen) draws with each and keeps the first whose picture equals the CPU path's:
 *   L0 as wii_gx.c gives them: one loader per array, or one for all inputs whose values lie together (wii_gx_opt_together,
 *      2026-12-23); fixed attributes (GPUREG_FIXEDATTRIB) for the other inputs
 *   L1 removed (each fixed input a float4 read with stride 0: the GPU of the 2DS stopped, hardware run 7); acts as L2
 *   L2 no fixed attributes: each fixed input repeated per vertex (ubyte4 when its values are 0..255 integers, else float4)
 *   L3 one loader: all inputs interleaved per vertex, the float4 ones first, then the ubyte4 ones
 * Hardware rule (3dbrew GPU/Pitfalls, GPU/Internal Registers): a buffer's stride must be exactly the size of its
 * attributes, else the PICA draws nothing or freezes; Azahar does not care. So an array's component count is raised to
 * fill its stride (short3 in 8 bytes = short4). wii_xf_layout_hw_bad checks it (tests, gx_replay on real frames).
 * Hardware run 7 (2026-12-22): L0 drew nothing because of the shader (gx_xf.v.pica: texcoords written twice).
 * Attribute k of the layout feeds shader input reg[k]; a buffer lists its attributes in memory order.
 */
#ifndef WII_XF_LAYOUT_H
#define WII_XF_LAYOUT_H
#include <stdint.h>
#include "wii_gx.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WII_XF_LAYOUTS 4
extern const char* const wii_xf_layout_names[WII_XF_LAYOUTS];

typedef struct WiiXfBuf {
    const uint8_t* p;                 /* the first vertex */
    unsigned stride;                  /* bytes per vertex = the size of its attributes */
    unsigned n;                       /* attributes in this buffer, memory order: attr[0 .. n-1] */
    uint8_t attr[WII_GX_XF_INPUTS];
} WiiXfBuf;

typedef struct WiiXfLayout {
    int nattr;                        /* attributes: k = 0 .. nattr-1 */
    uint8_t reg[WII_GX_XF_INPUTS];    /* attribute k -> shader input v<reg[k]> */
    uint8_t fmt[WII_GX_XF_INPUTS];    /* attribute k: WII_GX_XF_* format and components; cnt 0 = fixed attribute */
    uint8_t cnt[WII_GX_XF_INPUTS];
    float fixed[WII_GX_XF_INPUTS][4]; /* attribute k when cnt[k] == 0 */
    int nbuf;
    int bad;                          /* L0, fold: a buffer is not what the PICA takes (its stride, below): use L3 */
    WiiXfBuf buf[WII_GX_XF_INPUTS];
} WiiXfLayout;

/* Bytes of `out` layout `layout` needs for nv vertices (0 for L0). */
unsigned wii_xf_layout_bytes(const WiiGxXf* x, unsigned nv, int layout);
/* Builds the layout: arrays of x read from data (+ in[i].off), new data written to out (16-byte aligned,
 * wii_xf_layout_bytes long). */
void wii_xf_layout_build(const WiiGxXf* x, const uint8_t* data, unsigned nv, int layout, uint8_t* out, WiiXfLayout* l);
/* L0 for a short path of the shader (wii_xf_fold.h; kind, norm: WiiXfFold's): only the inputs it reads. The normals of the
 * units in norm once, as input WII_XF_IN_NRM. */
#define WII_XF_IN_NRM 6
#define WII_XF_IN_NONE 8              /* and up: read by no path */
void wii_xf_layout_fold(const WiiGxXf* x, const uint8_t* data, int kind, unsigned norm, WiiXfLayout* l);
/* 0: the layout keeps the PICA's rules (stride == attribute sizes, 1..255, aligned to the largest component). */
int wii_xf_layout_hw_bad(const WiiXfLayout* l);
/* The PICA vertex loader as Azahar does it (host model, tests): vertex v's shader inputs. Each attribute of a buffer
 * starts at the next multiple of its component size; components past cnt get fill (NULL: 0, 0, 0, 1). in: the shader's 16 */
void wii_xf_layout_load(const WiiXfLayout* l, unsigned v, const float fill[4], float in[][4]);

#ifdef __cplusplus
}
#endif
#endif
