/* gx_direct.h - writes the GPU commands of a GPU-transform draw (gx_xf.v.pica, xf mode) straight into the command buffer.
 *
 * Why: per draw citro3d looks at all its state (2 x 100 uniform flags one by one, a function call and a memcpy per register
 * group) and writes the whole group when one value changed: ~43% of the GX thread on the world map (Azahar run 33,
 * 2026-12-22). This writes the same registers with the same values, but only those that differ from what it wrote last.
 * It covers what differs between two GPU-transform draws: combiner, textures, blend / alpha / depth, culling, vertex arrays, fixed
 * attributes, uniforms, the draw. Everything else (render target, viewport, shader, ...) must already be on the
 * GPU: gx_citro.c lets citro3d make the first such draw after any other work, then calls gxd_reset.
 * The register values follow the disassembly of libcitro3d.a (C3Di_UpdateContext, C3D_UpdateUniforms, C3D_DrawElements).
 * Portable: tested on the host (test_gx_direct.c); against citro3d itself on the 3DS / Azahar with --gx-direct-check.
 */
#ifndef GX_DIRECT_H
#define GX_DIRECT_H
#include <stdint.h>
#include "wii_gx.h"
#include "wii_xf_fold.h"
#include "wii_xf_layout.h"
#ifdef __cplusplus
extern "C" {
#endif

#define GXD_BLOCK (5u + 6u * WII_PICA_TEXUNITS)   /* pscale csel cmat casel cacst, us uo up(3) uk per unit */
#define GXD_LAY_KEY ((3u * WII_GX_XF_INPUTS + 3u) / 4u + 1u)
#define GXD_MAX_WORDS 1200u            /* one gxd_draw writes at most this many words */

typedef struct GxdTex { uint32_t r[5], type; } GxdTex;   /* border, height | width << 16, param, lod, physical address / 8; format */

typedef struct GxDirect {
    int known;                         /* 0: nothing but u[] is known about the GPU's registers (gxd_reset) */
    WiiPicaState st;                   /* the state tev .. depth below were made from */
    uint32_t tev[WII_PICA_STAGES][5], tevbuf, bufcolor, blend, alpha, depth, gas;
    GxdTex tex[WII_PICA_TEXUNITS];
    uint32_t attr[2], perm, buf[WII_GX_XF_INPUTS][3];
    int nattr, nbuf;                   /* buffers in use (the others are zero) */
    uint32_t fix_val[WII_GX_XF_INPUTS][4], fix_enc[WII_GX_XF_INPUTS][3];   /* the last fixed value of each input, packed */
    float u[96][4];                    /* float uniforms on the GPU (x, y, z, w) */
    float blk[GXD_BLOCK][4];           /* of those, WiiGxXf's from pscale to uk, in its order: compared in one go ... */
    uint8_t blk_reg[GXD_BLOCK];        /* ... and which uniform each is */
    uint32_t lay_key[GXD_LAY_KEY];     /* reg, fmt, cnt, nattr of the layout attr / perm were made from */
    uint32_t bools;
    uint32_t pend[3];                  /* matrix rows (bits) changed and not sent: most short paths do not read them */
    int over;                          /* a short path's vectors lie over proj .. u0k: blk[] is not what the GPU has */
    uint32_t cull;                     /* register 0x40 */
    uint32_t sci[3]; int pix_w, pix_h, flip;    /* the scissor's registers; gx_scissor.h: the EFB target's size (gxd_draw's caller) */
    int zmode;                         /* gx_zrange.h: how the caller's clip matrix turns the depth (the test goes with it) */
    uint64_t draws, words, folded;
} GxDirect;

/* Someone else (citro3d) wrote registers: the next draw writes all of its own. u[] and bools must be set to what the GPU has. */
void gxd_reset(GxDirect* d);
/* st is what the last draw had: gxd_draw may get st = tex = NULL */
int gxd_same_state(const GxDirect* d, const WiiPicaState* st);
/* The commands of one draw at cmd (GXD_MAX_WORDS free); returns the end. tex: the 3 units (dummies included); lay: the
 * vertex inputs, off[b] = physical address of buffer b's first vertex - base; idx_off: the indices' likewise; clip: view
 * space -> the render target's clip space (its matrix * x->view_clip); fold: wii_xf_fold's result (a short path of the shader)
 * or NULL (the general one). x->rows_dirty rows are taken (sent when a draw of the general path needs them: pend). */
uint32_t* gxd_draw(GxDirect* d, uint32_t* cmd, const WiiPicaState* st, const GxdTex tex[WII_PICA_TEXUNITS], const WiiGxXf* x,
                   const WiiGxXfLoc* loc, const float clip[4][4], const WiiXfFold* fold, const WiiXfLayout* lay,
                   const uint32_t off[WII_GX_XF_INPUTS], uint32_t idx_off, unsigned nidx);

/* Another part of the indices of the draw just written (at most 32 words) */
uint32_t* gxd_again(GxDirect* d, uint32_t* cmd, uint32_t idx_off, unsigned nidx);

/* PICA float24 (1 sign, 7 exponent, 16 mantissa bits) as libctru's f32tof24 */
uint32_t gxd_f24(float f);
/* Reads a command list into a register file (tests, --gx-direct-check): reg[0x400] by mask, float uniforms, fixed attributes;
 * calls draw(user) at every GPUREG_DRAWELEMENTS write. 0 = well formed. */
typedef struct GxdRegs { uint32_t reg[0x400]; uint32_t unif[96][4]; uint32_t fix[16][3]; uint32_t uidx, un, fidx, fn; uint64_t draws, cache_clears; } GxdRegs;
int gxd_parse(GxdRegs* g, const uint32_t* cmd, const uint32_t* end, void (*draw)(void* user, const GxdRegs* g), void* user);

#ifdef __cplusplus
}
#endif
#endif
