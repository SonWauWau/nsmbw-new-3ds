/*
 * wii_gx_batch.h - where gx_citro.c (3DS) puts one frame's vertices and indices, and which GPU draws it makes.
 * Portable (no citro3d) so the host can test it: test_wii_gx_batch.c.
 *
 * Why it exists (run 16, 2026-12-13): the world map hands the backend ~133000 triangle-list vertices a frame
 * (host dump d150: 44456 triangles a frame; the old VBO held 89367) -> "vbo full" for ~4850 draws every frame,
 * and the XFB present quad came from the same full buffer -> the whole picture black.
 * Now: vertices are not repeated (wii_gx.c gives each draw's vertices + u16 triangle indices; d150 peak 80611
 * vertices a frame), and quads (EFB copies, clears, present) may use the last `reserve` vertices, game draws may
 * not: a frame with too many draws loses draws (counted), never its present.
 *
 * The PICA reads index i of a draw as vertex base + i, base = the attribute buffer start (C3D_BufInfo). With u16
 * indices one base reaches 65536 vertices, so the base moves forward (ops->set_base) when a draw or quad would
 * not fit below base + 65536. Consecutive draws with an identical state, the same base and contiguous indices are
 * sent as one triangle list (ops->draw_elements). A new run of indices starts 16-byte aligned.
 * Both buffers are reset at wii_gx_batch_begin (frame begin: the GPU has finished the previous frame).
 * The caller must call wii_gx_batch_flush before any GPU state change of its own (the pending run is drawn with
 * the state applied when it started).
 */
#ifndef WII_GX_BATCH_H
#define WII_GX_BATCH_H
#include "wii_gx.h"
#ifdef __cplusplus
extern "C" {
#endif

#define WII_GX_BATCH_BASE_SPAN 65536u    /* vertices one base reaches with u16 indices */
#define WII_GX_BATCH_IDX_ALIGN 8u        /* indices: a run starts at a multiple of 8 (16 bytes) */

typedef struct WiiGxBatchOps {
    void (*set_base)(void* user, const WiiPicaVtx* base);                 /* index 0 = this vertex from now on */
    void (*apply)(void* user, const WiiPicaState* st);                    /* GPU state of the next draw_elements */
    void (*draw_elements)(void* user, const uint16_t* idx, unsigned n);   /* triangle list, indices from base */
    void (*draw_quad)(void* user, unsigned first);                        /* 4-vertex strip at base + first */
} WiiGxBatchOps;

typedef struct WiiGxBatch {
    WiiPicaVtx* vbo; unsigned vbo_cap, reserve;  /* game draws may use vbo_cap - reserve vertices, quads all */
    uint16_t* ibo; unsigned ibo_cap;
    const WiiGxBatchOps* ops; void* user;
    unsigned vbo_used, ibo_used, base;           /* this frame; base = vertex index 0 of the GPU's indices */
    unsigned pend_first, pend_n;                 /* the run not sent yet: ibo[pend_first .. +pend_n) (0 = none) */
    WiiPicaState pend_st;
    /* statistics (never reset by the batch) */
    uint64_t draws, runs, quads, rebases, raws;
    uint64_t dropped_vbo, dropped_ibo, dropped_quads;
    unsigned peak_v, peak_i;                     /* largest vbo_used / ibo_used of a frame (caller may reset) */
} WiiGxBatch;

void wii_gx_batch_init(WiiGxBatch* b, WiiPicaVtx* vbo, unsigned vbo_cap, unsigned reserve, uint16_t* ibo,
                       unsigned ibo_cap, const WiiGxBatchOps* ops, void* user);
/* New frame: both buffers empty, base = the VBO start (ops->set_base). */
void wii_gx_batch_begin(WiiGxBatch* b);
/* One GX draw (wii_gx.h draw interface: nv vertices, ni indices < nv). merge = it may join the pending run.
 * 1 = queued, 0 = dropped (no room: dropped_vbo / dropped_ibo). */
int  wii_gx_batch_draw(WiiGxBatch* b, const WiiPicaState* st, const WiiPicaVtx* v, unsigned nv, const uint16_t* idx,
                       unsigned ni, int merge);
/* Sends the pending run. */
void wii_gx_batch_flush(WiiGxBatch* b);
/* A quad (triangle strip q[0..3]) drawn now with the caller's GPU state (call wii_gx_batch_flush BEFORE setting
 * that state). May use the reserve. 0 = no room at all (dropped_quads). */
int  wii_gx_batch_quad(WiiGxBatch* b, const WiiPicaVtx q[4]);
/* Room for a draw the caller makes itself (the GPU transform, wii_gx.h xf_alloc): `bytes` of vertex data in the VBO
 * (16-aligned, whole vertex slots) and n indices (16-byte aligned) in the index buffer. Sends the pending run first
 * (draw order). The game draws' limit applies (not the reserve). NULL = no room (dropped_vbo / dropped_ibo; *idx
 * untouched). The base is not moved: the caller points the GPU at its own arrays and must ops->set_base(b->vbo +
 * b->base) again before the next wii_gx_batch_draw / _quad. */
uint8_t* wii_gx_batch_raw(WiiGxBatch* b, unsigned bytes, unsigned n, uint16_t** idx);

#ifdef __cplusplus
}
#endif
#endif
