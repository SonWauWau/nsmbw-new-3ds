/*
 * wii_gx_soft.h - host software model of the PICA pipeline wii_gx.h feeds (clip, rasterize, nearest texture
 * sampling of the tiled data, texture combiner, alpha test, depth, blend). Purpose: check the GX -> PICA
 * translation offline (tools/gx_replay.c, compare with gx_render.py) before it runs in citro3d.
 * Combiner formulas from memory of Citra's rasterizer (REPLACE in0, MODULATE in0*in1, ADD min(in0+in1,1),
 * ADD_SIGNED in0+in1-0.5, INTERPOLATE in0*in2+in1*(1-in2), SUBTRACT max(in0-in1,0), MULTIPLY_ADD in0*in1+in2,
 * ADD_MULTIPLY min(in0+in1,1)*in2; then scale 1/2/4 and clamp to 0..1). Not checked against hardware.
 */
#ifndef WII_GX_SOFT_H
#define WII_GX_SOFT_H
#include "wii_gx.h"
#ifdef __cplusplus
extern "C" {
#endif

#define WII_GX_SOFT_EFB_W 640
#define WII_GX_SOFT_EFB_H 528
typedef struct WiiGxSoft {
    int w, h;                        /* last XFB copy rectangle = NDC -1..1 (wii_gx.h neutral space) */
    int rect_x, rect_y;
    float* rgba;                     /* the whole EFB (WII_GX_SOFT_EFB_W x _H) x 4, like gx_render.py */
    uint32_t* z;                     /* 24-bit depth, same size */
    uint32_t copies;                 /* EFB -> XFB copies seen */
    int64_t target;                  /* frame (copy index) to draw; -1 = none */
    int64_t before;                  /* so many frames before it are drawn too: what they copy into textures */
    uint8_t* frame;                  /* RGB8 of the target frame once done (w*h*3), NULL before */
    int frame_w, frame_h;
    uint64_t pixels, tris_drawn;
    uint64_t efb_tex_copies;         /* EFB -> texture copies filled */
    uint64_t bad_index;              /* triangles with an index >= the draw's vertex count (skipped; must stay 0) */
    int32_t* owner;                  /* debug (gx_replay --owner): per EFB pixel, cur_draw of its last writer */
    int32_t cur_draw;
    int32_t watch;                   /* debug (gx_replay --owner): pixel index + 1 whose every write is printed */
    /* target WII_GX_SOFT_ALL: every frame is drawn and handed to on_frame (RGB8, w x h) at its XFB copy */
    void (*on_frame)(void* user, const uint8_t* rgb, int w, int h, uint32_t index);
    void* on_frame_user;
} WiiGxSoft;

#define WII_GX_SOFT_ALL (-2)
void wii_gx_soft_init(WiiGxSoft* s, int64_t target);
void wii_gx_soft_free(WiiGxSoft* s);
void wii_gx_soft_backend(WiiGxSoft* s, WiiGxBackend* be);   /* fills be (tex_* use malloc) */

/* The combiner of one pixel, exposed for the TEV tests: in = primary color and texture colors (0..1). */
void wii_gx_soft_combine(const WiiPicaState* st, const float prim[4], const float tex[WII_PICA_TEXUNITS][4], float out[4]);

#ifdef __cplusplus
}
#endif
#endif
