/*
 * gx_citro.c - citro3d backend of wii_gx.h (3DS only): draws what wii_gx.c decoded from the game's GP stream.
 * Its host twin is wii_gx_soft.c (software model of the same PICA pipeline, checked against gx_render.py by
 * test_wii_gx.py); everything below that is only on the GPU is NOT tested offline, only by running it in Azahar.
 *
 * Layout:
 *   EFB    = 320x264 pixels in the lower left of a 512x512 RGBA8 VRAM texture used as render target, with a D24S8 depth
 *            buffer: half the Wii EFB (640x528), so the 320x228 picture goes to the screen 1:1. Up to CIA 38 it was the
 *            whole 512x512 (--gx-efb-full): 3.1 times the pixels, for a picture the screen cannot show; the 2DS needed
 *            46 ms a frame on the world map (hardware run 8). The vertex shader matrix maps wii_gx's "neutral" clip space (the last
 *            EFB->XFB copy rectangle = -1..1) onto the whole EFB, so draws below the XFB rectangle (light maps at
 *            rows 456-520) are not clipped. EFB row 0 (top) is at NDC y = +1, i.e. texture t = 1.
 *   EFB -> texture copy = a textured quad from the EFB texture into the copy's own texture (a VRAM render target
 *            made on first use; its CPU data pointer is cleared, so wii_gx.c does not bake or read it).
 *            GX texel row 0 goes to t = 0, which is where wii_gx.c's texcoords (t * ih / h) look for it.
 *            Half-size copies sample with the linear filter (~ the GX 2x2 box filter).
 *   XFB copy = a textured quad from the EFB texture onto the top screen (320x228, 4:3, centered), C3D_FrameEnd.
 *   GX clears (only the copy rectangle) = a constant-color quad with depth test ALWAYS and the GX write masks.
 * ASSUMED, NOT VERIFIED (check in Azahar): a texture render target is written the way it is sampled (NDC y = -1 at
 * t = 0, as in OpenGL; citro2d's render-to-texture sub-texture top = 1 says so). If the game or the light maps are
 * upside down, flip EFB_FLIP_T / COPY_FLIP_T below.
 * Not done (v1): GX scissor, logic ops (wii_gx counts them), stereo.
 * citro3d rules learned from its source (2026-12-13, after run 11 in Azahar did ~32000 NULL accesses):
 *   C3D_TexBind(unit > 0, NULL) reads NULL->type: unused units get a dummy texture instead;
 *   C3D_RenderTargetClear with a depth bit on a target without depth fills from address 0: colour only there;
 *   C3D_RenderTargetDelete inside a frame = svcBreak: copy targets are never deleted, they go to a pool by size;
 *   C3D_RenderTargetCreateFromTex needs a VRAM texture (no linear fallback).
 * Frames: frame_begin = gpu_begin (bounded wait): a frame is skipped (state still decoded) while the GPU
 * is busy with the last one. Vertex buffer and textures freed during a frame are recycled after the next begin.
 * Draws (CIA 18): indexed. Each GX draw's vertices go once into the VBO, its triangles as u16 indices into the index
 * buffer; consecutive draws with an identical state are one C3D_DrawElements. Placement, the attribute base moves
 * (u16 reach), merging and the quad reserve are wii_gx_batch.c (host-tested: test_wii_gx_batch.c). Before CIA 18 the
 * world map overflowed the triangle-list VBO every frame and the XFB present quad was dropped with it: all black.
 * GPU transform (CIA 21, after run 19: the CPU vertex transform was ~61% of the world map's frame): one shader,
 * gx_xf.v.pica, two modes. Pass mode (b_xf off) draws what wii_gx.c transformed on the CPU (WiiPicaVtx, batched as
 * above) and the quads. Xf mode draws a run of GX draws from its raw attributes (wii_gx.h WiiGxXf: one array per
 * shader input in a raw room of the VBO, wii_gx_batch_raw; fixed attributes for inputs without one) with the GX
 * matrices mirrored into uniforms (XF rows 0..65, only the rows written since the last xf draw are sent); each xf
 * run is its own C3D_DrawElements. The shader binary and wii_gx.c's packing are checked on the host (tools/gx_replay
 * --xf --xf-check runs this shader in wii_pica_vsh.c against the CPU transform); the citro3d calls below are not.
 * Uniform locations come from the SHBIN by name (wii_gx_xf_locate); a mismatch turns the GPU transform off.
 */
#include <3ds.h>
#include <citro3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "gx_citro.h"
#include "gx_efbwin.h"
#include "gx_copysize.h"
#include "gx_direct.h"
#include "gx_stream.h"
#include "gx_order.h"
#include "gx_zrange.h"
#include "wii_gx.h"
#include "wii_gx_batch.h"
#include "wii_gxthread.h"
#include "wii_irq.h"
#include "wii_words.h"
#include "gx_frames.h"
#include "gx_res.h"
#include "gx_show.h"
#include "gx_scissor.h"
#include "wii_xf_chunk.h"
#include "wii_xf_fold.h"
#include "wii_xf_layout.h"
#include "gx_probe.h"
#include "snd_ndsp.h"
#include "wii_launcher.h"
#include "gx_xf_shbin.h"

/* wii_gx.h's PICA_* values are libctru's */
_Static_assert((int)PICA_SRC_PRIMARY == (int)GPU_PRIMARY_COLOR && (int)PICA_SRC_TEX0 == (int)GPU_TEXTURE0 && (int)PICA_SRC_TEX1 == (int)GPU_TEXTURE1 &&
               (int)PICA_SRC_TEX2 == (int)GPU_TEXTURE2 && (int)PICA_SRC_PREVIOUS_BUFFER == (int)GPU_PREVIOUS_BUFFER &&
               (int)PICA_SRC_CONSTANT == (int)GPU_CONSTANT && (int)PICA_SRC_PREVIOUS == (int)GPU_PREVIOUS, "TEV sources");
_Static_assert((int)PICA_OPC_COLOR == (int)GPU_TEVOP_RGB_SRC_COLOR && (int)PICA_OPC_1M_COLOR == (int)GPU_TEVOP_RGB_ONE_MINUS_SRC_COLOR &&
               (int)PICA_OPC_ALPHA == (int)GPU_TEVOP_RGB_SRC_ALPHA && (int)PICA_OPC_1M_ALPHA == (int)GPU_TEVOP_RGB_ONE_MINUS_SRC_ALPHA &&
               (int)PICA_OPC_R == (int)GPU_TEVOP_RGB_SRC_R && (int)PICA_OPC_1M_R == (int)GPU_TEVOP_RGB_ONE_MINUS_SRC_R &&
               (int)PICA_OPC_G == (int)GPU_TEVOP_RGB_SRC_G && (int)PICA_OPC_1M_G == (int)GPU_TEVOP_RGB_ONE_MINUS_SRC_G &&
               (int)PICA_OPC_B == (int)GPU_TEVOP_RGB_SRC_B && (int)PICA_OPC_1M_B == (int)GPU_TEVOP_RGB_ONE_MINUS_SRC_B, "TEV RGB operands");
_Static_assert((int)PICA_OPA_ALPHA == (int)GPU_TEVOP_A_SRC_ALPHA && (int)PICA_OPA_1M_ALPHA == (int)GPU_TEVOP_A_ONE_MINUS_SRC_ALPHA &&
               (int)PICA_OPA_R == (int)GPU_TEVOP_A_SRC_R && (int)PICA_OPA_1M_R == (int)GPU_TEVOP_A_ONE_MINUS_SRC_R &&
               (int)PICA_OPA_G == (int)GPU_TEVOP_A_SRC_G && (int)PICA_OPA_1M_G == (int)GPU_TEVOP_A_ONE_MINUS_SRC_G &&
               (int)PICA_OPA_B == (int)GPU_TEVOP_A_SRC_B && (int)PICA_OPA_1M_B == (int)GPU_TEVOP_A_ONE_MINUS_SRC_B, "TEV alpha operands");
_Static_assert((int)PICA_REPLACE == (int)GPU_REPLACE && (int)PICA_MODULATE == (int)GPU_MODULATE && (int)PICA_ADD == (int)GPU_ADD &&
               (int)PICA_ADD_SIGNED == (int)GPU_ADD_SIGNED && (int)PICA_INTERPOLATE == (int)GPU_INTERPOLATE && (int)PICA_SUBTRACT == (int)GPU_SUBTRACT &&
               (int)PICA_MULTIPLY_ADD == (int)GPU_MULTIPLY_ADD && (int)PICA_ADD_MULTIPLY == (int)GPU_ADD_MULTIPLY, "TEV functions");
_Static_assert((int)PICA_NEVER == (int)GPU_NEVER && (int)PICA_ALWAYS == (int)GPU_ALWAYS && (int)PICA_EQUAL == (int)GPU_EQUAL && (int)PICA_NOTEQUAL == (int)GPU_NOTEQUAL &&
               (int)PICA_LESS == (int)GPU_LESS && (int)PICA_LEQUAL == (int)GPU_LEQUAL && (int)PICA_GREATER == (int)GPU_GREATER && (int)PICA_GEQUAL == (int)GPU_GEQUAL, "tests");
_Static_assert((int)PICA_BLEND_ADD == (int)GPU_BLEND_ADD && (int)PICA_BLEND_SUBTRACT == (int)GPU_BLEND_SUBTRACT &&
               (int)PICA_BLEND_REVERSE_SUBTRACT == (int)GPU_BLEND_REVERSE_SUBTRACT, "blend equations");
_Static_assert((int)PICA_BF_ZERO == (int)GPU_ZERO && (int)PICA_BF_ONE == (int)GPU_ONE && (int)PICA_BF_SRC_COLOR == (int)GPU_SRC_COLOR &&
               (int)PICA_BF_1M_SRC_COLOR == (int)GPU_ONE_MINUS_SRC_COLOR && (int)PICA_BF_DST_COLOR == (int)GPU_DST_COLOR &&
               (int)PICA_BF_1M_DST_COLOR == (int)GPU_ONE_MINUS_DST_COLOR && (int)PICA_BF_SRC_ALPHA == (int)GPU_SRC_ALPHA &&
               (int)PICA_BF_1M_SRC_ALPHA == (int)GPU_ONE_MINUS_SRC_ALPHA && (int)PICA_BF_DST_ALPHA == (int)GPU_DST_ALPHA &&
               (int)PICA_BF_1M_DST_ALPHA == (int)GPU_ONE_MINUS_DST_ALPHA, "blend factors");
_Static_assert((int)PICA_WRAP_CLAMP == (int)GPU_CLAMP_TO_EDGE && (int)PICA_WRAP_REPEAT == (int)GPU_REPEAT && (int)PICA_WRAP_MIRROR == (int)GPU_MIRRORED_REPEAT, "wrap");
_Static_assert(sizeof(WiiPicaVtx) == 44, "vertex layout of gx_xf.v.pica pass mode");
_Static_assert((int)WII_GX_XF_BYTE == (int)GPU_BYTE && (int)WII_GX_XF_UBYTE == (int)GPU_UNSIGNED_BYTE && (int)WII_GX_XF_SHORT == (int)GPU_SHORT &&
               (int)WII_GX_XF_FLOAT == (int)GPU_FLOAT, "vertex formats");

#define EFB_W 640
#define EFB_H 528
#define EFB_TEX 512                       /* EFB render target texture: EFB_TEX x EFB_TEX */
#define EFB_PIX_H 264                     /* the part of it that holds the EFB (NDC -1..1, from its corner s = t = 0) is 320 or 512 (gx_res.h) x 264 */
#define EFB_FLIP_T 0                      /* 1: EFB row 0 at t = 0 instead of t = 1 (see the header comment) */
#define COPY_FLIP_T 0                     /* 1: EFB copies stored with GX row 0 at t = 1 */
#define CMDBUF_BYTES (1024 * 1024)
/* Per frame peaks of the host dumps (gx_replay --null): vertices 80611 (world map d150) / 87571 (zb150) = 3.76 MB,
 * indices 161205 / 173139. (The old "80600 vertices = 3.4 MB" comment counted GX vertices while the VBO got
 * triangle lists: 44456 triangles = 133000 vertices a frame on the world map.) */
#define VBO_BYTES (3840 * 1024)
#define VBO_VERTS (VBO_BYTES / sizeof(WiiPicaVtx))
#define IBO_INDICES (192 * 1024)          /* u16: 384 KB */
#define QUAD_RESERVE 1024                 /* VBO vertices only quads may use (EFB copies, clears, present: ~45 a frame) */
#define SCREEN_W (gx_citro_opt_wide ? 800 : 400)     /* columns of the top screen (its long side) */
#define SCREEN_H 240
#define DISPLAY_FLAGS (GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) | \
                       GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) | \
                       GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))

typedef struct CTex {                     /* the backend handle of a WiiGxTex */
    C3D_Tex tex;
    C3D_RenderTarget* rt;                 /* EFB copy textures: render target (VRAM) */
    struct CTex* next_free;               /* deferred free list / render target pool */
    int copy_lost;                        /* an EFB copy found no VRAM: sampled as transparent black, not white */
    u32 px_pic;                           /* the picture px was asked for with */
    WiiGxTex* gt; uint8_t* px;            /* small EFB copies: whose storage this is, its texels for the CPU (wii_gx.h want_px) */
    int levels;                           /* smaller levels behind the texture (wii_gx.h tex_alloc_mips) */
} CTex;
/* The level the GPU reads = log2(texels a pixel) + this, rounded: at 2 texels a pixel (what is one to one on the Wii: the EFB is
 * halved here) the half-size level, whatever little the size is off. In 1/256. */
#define MIP_BIAS (-102)
#define RT_POOL 64

static struct {
    int on;
    DVLB_s* dvlb;
    shaderProgram_s prog;
    WiiGxXfLoc loc;                       /* uniform locations of gx_xf.v.pica (loc.proj: both modes) */
    int xf_ok;                            /* the GPU transform is offered to wii_gx.c */
    int xf_mode;                          /* the GPU is set up for xf draws (attributes, buffers, b_xf, proj) */
    int block[32], nblock;                /* float uniform registers of an xf draw other than the xfm rows */
    float efb_proj[4][4];                 /* efb_mtx row-major (xf mode: composed with the GX projection) */
    C3D_AttrInfo ai_pass;                 /* pass mode attribute layout (WiiPicaVtx) */
    uint64_t xf_attr_key; int xf_attr_valid;
    C3D_Tex efb_tex[2];                   /* the same memory twice: rows 0.. and rows 8.. (gx_efbwin.h) */
    C3D_RenderTarget* efb;
    C3D_RenderTarget* top;
    WiiPicaVtx* vbo;
    uint16_t* ibo;
    WiiGxBatch batch;                     /* this frame's vertices / indices, merging (wii_gx_batch.h) */
    int in_frame;                         /* C3D_FrameBegin succeeded, C3D_FrameEnd not yet called */
    int res_now;                          /* level of gx_res.h this frame is drawn at (gxr_width) */
    int last_skipped;                     /* the previous frame was skipped (its end-of-frame clear is missing) */
    int rect_x, rect_y, rect_w, rect_h;   /* last EFB -> XFB copy rectangle (neutral clip space of the draws) */
    C3D_Mtx efb_mtx, ident;
    int state_valid;                      /* applied == the GPU state of the EFB draws */
    WiiPicaState applied;
    CTex* free_now;                       /* freed during the current frame: deleted after the next begin */
    CTex* free_later;
    CTex* rt_pool;                        /* copy render targets wii_gx.c let go: reused; deleted only between frames */
    int trim_pool;                        /* a VRAM allocation failed: delete the pool after this frame */
    C3D_Tex dummy;                        /* bound to unused texture units */
    int top_w, top_h;                     /* the picture's size on it: its borders are black */
    C3D_Tex nothing;                      /* transparent black: a copy that found no VRAM (copy_lost) */
    uint8_t clear_rgba[4];
    uint32_t clear_z;
    GxCitroStats st;
    unsigned f_draws, f_gpu, f_copies, f_presents, f_dropped, f_xf;        /* this frame */
    unsigned lf_draws, lf_gpu, lf_copies, lf_presents, lf_dropped, lf_xf;  /* the last finished frame (probe) */
    unsigned lf_cmd;                                                       /* command buffer words of that frame */
    int lf_merge;
    u64 fe_end;                           /* system tick of the last C3D_FrameEnd: the GPU got that frame */
    double tail_ms;                       /* how long after it the GPU needed for the last frame that is finished; < 0: unknown */
    unsigned row;                         /* frames left out in a row */
} C;

static WiiGxBackend g_be;
static void pass_mode(void);
static void stream_split(void);
int gx_citro_opt_stream = 1;                         /* the GPU gets a frame in parts while the rest is decoded (gx_stream.h);
                                                        0: --gx-no-stream, 2: very small parts (main.c's start-up test) */
int gx_citro_opt_two = 1;                            /* a frame begins while the GPU still draws the last one (gx_frames.h); 0: --gx-one-frame */
unsigned gx_citro_opt_slow_gpu = 0;                  /* --gx-slow-gpu MS */
int gx_citro_opt_use_check = 0;                      /* --gx-use-check */
int gx_citro_opt_merge = 1, gx_citro_opt_copies = 1, gx_citro_opt_ab = 0;
int gx_citro_opt_zin = 1, gx_citro_opt_bisect = 1;   /* gx_zrange.h; main.c start-up variant test */
int gx_citro_opt_zrev = 1;                           /* depth reversed (gx_zrange.h, hardware run 8); 0: --gx-z-forward */
int gx_citro_opt_efbfull = 0;                        /* --gx-efb-full: the EFB in 512x512 pixels (CIA 38) */
int gx_citro_opt_res = 0;                            /* pixels a row of the picture: 0 by the GPU's time (gx_res.h), --gx-res 320 / 512 */
int gx_citro_opt_wide = 1;                           /* the top screen's 800-pixel mode (not on an Old 2DS); --gx-no-wide */
static GxRes g_res;
int gx_citro_opt_pace = 1;                           /* one picture a refresh, the game's clock follows the screen (gx_show.h); --gx-no-pace: as up to CIA 42 */
int gx_citro_opt_fold = 1;                           /* the shader's short path where it can (wii_xf_fold.h); 0: --gx-no-fold */
int gx_citro_opt_bench = 1;                          /* gx_bench.h at the start; 0: --gx-no-bench */
int gx_citro_opt_chunks = 1;                         /* and of the others only the parts that can be seen; 0: --gx-no-chunks */
int gx_citro_opt_cull = 1;                           /* runs that are wholly off screen are not drawn; 0: --gx-no-cull */
static int zmode(void) { return (gx_citro_opt_zin ? GX_Z_IN : 0) | (gx_citro_opt_zrev ? GX_Z_REV : 0); }
int gx_citro_opt_fullflush = 1;                      /* frame_end: citro3d's whole-linear-heap flush (default again:
                                                        run 6 log, EFB copies + present incl. the flush = 0.3% of GX time);
                                                        --gx-partial-flush: only the frame's VBO + index ranges */
int gx_citro_opt_layout = 0;                         /* wii_xf_layout.h L0-L3 for GPU-transform draws (main.c start-up
                                                        test picks one; args.txt --gx-layout N) */
unsigned gx_citro_opt_budget_mb, gx_citro_opt_frameskip, gx_citro_opt_fake_stop;
int gx_citro_opt_copysmall = 1;                      /* EFB copy textures at most 512x256 (gx_copysize.h); 0: --gx-copy-full */
int gx_citro_opt_direct = 1;                         /* GPU-transform draws write their commands themselves (gx_direct.h) */
int gx_citro_opt_direct_check = 0;                   /* ... and every one is compared with what citro3d writes */
int gx_citro_opt_order_check = 0;                    /* gx_order.h over every frame sent in parts. Not with the check above: citro3d,
                                                        asked for each draw too, then sets the very flags that may be missing */
int gx_citro_opt_wait = 25;                          /* frame begin: wait up to N ms for the GPU (hw_pick.h gx_wait_ms);
                                                        0 = never (CIA 30: every 2nd frame skipped on hardware) */
unsigned gx_citro_opt_probe_every = 300;
int gx_citro_opt_probe_save = 0;                     /* probes also write probe/rNNNNN_lcd*.raw: each new file froze the
                                                        2DS for ~14 s (run 6), so only on request */
volatile unsigned gx_citro_frames_shown;

int gx_citro_option(const char* arg, const char* next)
{
    if (!strcmp(arg, "--gx-nomerge")) { gx_citro_opt_merge = 0; gx_citro_opt_ab = 0; return 1; }
    if (!strcmp(arg, "--gx-merge")) { gx_citro_opt_merge = 1; gx_citro_opt_ab = 0; return 1; }
    if (!strcmp(arg, "--gx-ab")) { gx_citro_opt_ab = 1; return 1; }
    if (!strcmp(arg, "--gx-nocopy")) { gx_citro_opt_copies = 0; return 1; }
    if (!strcmp(arg, "--gx-rgba8")) { wii_gx_opt_small_formats = 0; return 1; }
    if (!strcmp(arg, "--gx-slow-vtx")) { wii_gx_opt_fast_vtx = 0; return 1; }   /* the reference vertex path (A/B) */
    if (!strcmp(arg, "--gx-no-runs")) { wii_gx_opt_runs = 0; return 1; }        /* one backend draw per GX draw (A/B) */
    if (!strcmp(arg, "--gx-cpu-xf")) { wii_gx_opt_xf = 0; gx_citro_opt_bisect = 0; return 1; }   /* vertex transform on the CPU, no test */
    if (!strcmp(arg, "--gx-z-exact")) { gx_citro_opt_zin = 0; return 1; }       /* depth range not pulled in (gx_zrange.h) */
    if (!strcmp(arg, "--gx-z-forward")) { gx_citro_opt_zrev = 0; return 1; }    /* near = 0, far = 1 as up to CIA 38 (A/B) */
    if (!strcmp(arg, "--gx-res") && next) { const int w = atoi(next); gx_citro_opt_res = w == 320 || w == 512 ? w : 0; return 2; }     /* else by the GPU's time */
    if (!strcmp(arg, "--gx-measure-at") && next) { gx_citro_opt_measure_at = (unsigned)strtoul(next, NULL, 0); return 2; }
    if (!strcmp(arg, "--gx-separate")) { wii_gx_opt_together = 0; return 1; }     /* an array for each vertex value (CIA 43) */
    if (!strcmp(arg, "--gx-no-pace")) { gx_citro_opt_pace = 0; return 1; }      /* pictures go to the screen the moment they are finished, the game at 59.94 Hz (CIA 42) */
    if (!strcmp(arg, "--gx-no-wide")) { gx_citro_opt_wide = 0; return 1; }      /* the top screen in 400 columns (CIA 41) */
    if (!strcmp(arg, "--gx-wide")) { gx_citro_opt_wide = 2; return 1; }         /* in 800, also in an emulator */
    if (!strcmp(arg, "--gx-efb-full")) { gx_citro_opt_efbfull = 1; return 1; }  /* 512x512 pixels as up to CIA 38 (A/B) */
    if (!strcmp(arg, "--gx-no-fold")) { gx_citro_opt_fold = 0; gx_citro_opt_bisect = 0; return 1; }   /* general shader path only (A/B), no test */
    if (!strcmp(arg, "--gx-no-stream")) { gx_citro_opt_stream = 0; gx_citro_opt_bisect = 0; return 1; }   /* the GPU gets whole frames (A/B), no test */
    if (!strcmp(arg, "--gx-no-cull")) { gx_citro_opt_cull = 0; return 1; }      /* draw also what is off screen (A/B) */
    if (!strcmp(arg, "--gx-copy-one")) { wii_gx_opt_copy_two = 0; return 1; }   /* one texture an address, whatever its sizes (CIA 44) */
    if (!strcmp(arg, "--gx-no-mips")) { wii_gx_opt_mips = 0; return 1; }        /* textures without smaller levels (CIA 38) */
    if (!strcmp(arg, "--gx-no-redo")) { wii_gx_opt_redo = 0; return 1; }        /* pictures the game takes once are lost with a left-out frame (CIA 38) */
    if (!strcmp(arg, "--gx-one-frame")) { gx_citro_opt_two = 0; return 1; }     /* the GPU one frame at a time (CIA 39) */
    if (!strcmp(arg, "--gx-no-cullface")) { wii_gx_opt_cullface = 0; return 1; } /* both sides of every triangle (CIA 40) */
    if (!strcmp(arg, "--gx-no-bench")) { gx_citro_opt_bench = 0; return 1; }    /* no measurement of the GPU at the start (gx_bench.h) */
    if (!strcmp(arg, "--gx-no-chunks")) { gx_citro_opt_chunks = 0; return 1; }  /* runs are drawn whole (CIA 40) */
    if (!strcmp(arg, "--gx-no-order")) { wii_gx_opt_order = 0; return 1; }      /* kept runs in the game's order (CIA 44) */
    if (!strcmp(arg, "--gx-no-seams")) { wii_gx_opt_seams = 0; return 1; }      /* no smaller levels for cut-outs that repeat (CIA 44) */
    if (!strcmp(arg, "--gx-no-unify")) { wii_gx_opt_unify = 0; return 1; }      /* equal vertices of a run keep their own indices (CIA 40) */
    if (!strcmp(arg, "--gx-no-skip")) { wii_gx_opt_skip = 0; return 1; }        /* also what changes nothing is drawn (CIA 39) */
    if (!strcmp(arg, "--gx-slow-gpu") && next) { gx_citro_opt_slow_gpu = (unsigned)atoi(next); return 2; }
    if (!strcmp(arg, "--gx-use-check")) { gx_citro_opt_use_check = 1; return 1; }
    if (!strcmp(arg, "--gx-no-bisect")) { gx_citro_opt_bisect = 0; return 1; }  /* no start-up variant test (main.c) */
    if (!strcmp(arg, "--gx-full-flush")) { gx_citro_opt_fullflush = 1; return 1; }
    if (!strcmp(arg, "--gx-partial-flush")) { gx_citro_opt_fullflush = 0; return 1; }   /* CIA 29 frame end */
    if (!strcmp(arg, "--gx-copy-full")) { gx_citro_opt_copysmall = 0; return 1; }   /* CIA 31 copy sizes (A/B) */
    if (!strcmp(arg, "--gx-no-direct")) { gx_citro_opt_direct = 0; return 1; }   /* every draw through citro3d (A/B) */
    if (!strcmp(arg, "--gx-direct-check")) { gx_citro_opt_direct_check = 1; return 1; }
    if (!strcmp(arg, "--gx-order-check")) { gx_citro_opt_order_check = 1; return 1; }
    if (!strcmp(arg, "--gx-probe-save")) { gx_citro_opt_probe_save = 1; return 1; }
    if (!strcmp(arg, "--gx-probe-every") && next) { gx_citro_opt_probe_every = atoi(next) > 0 ? (unsigned)atoi(next) : 300u; return 2; }
    if (!strcmp(arg, "--gx-fake-stop") && next) { gx_citro_opt_fake_stop = (unsigned)atoi(next); return 2; }
    if (!strcmp(arg, "--gx-wait") && next) { gx_citro_opt_wait = atoi(next); return 2; }
    if (!strcmp(arg, "--gx-budget") && next) { gx_citro_opt_budget_mb = (unsigned)atoi(next); return 2; }
    if (!strcmp(arg, "--gx-frameskip") && next) { gx_citro_opt_frameskip = (unsigned)atoi(next); return 2; }
    if (!strcmp(arg, "--gx-layout") && next) { gx_citro_opt_layout = atoi(next); gx_citro_opt_bisect = 0; return 2; }   /* no test */
    return 0;
}

/* ---- probe (diagnostics): the top LCD buffers (linear memory, what the screen shows), two frames in a row = both
   buffers, with the GX counters; --gx-probe-save: also saved to sdmc:/nsmbw/probe/rNNNNN_lcd0.raw / _lcd1.raw. */
static void sync_stats(void);
static int g_probe_req;
static unsigned g_probe_retrace;
void gx_citro_probe(unsigned retrace) { g_probe_req = 1; g_probe_retrace = retrace; }
/* Probe results by retrace (buffer A): content = pixels neither black nor the colour of the screen centre (a frame of
   the clear colour only: 0); sig = mean (B+G+R)/3 of each 10x10 block of the top LCD (40 x 24). Kept for the last
   PROBE_KEEP probes (CIA 28 kept one: its variant test saw only the last window's result, hardware run 6).
   Written on the GX thread, read by main.c (retrace stored last). */
#define PROBE_KEEP 8
static struct { volatile unsigned retrace; int content; uint8_t sig[GX_CITRO_SIG_N]; } g_probe_res[PROBE_KEEP];
static unsigned g_probe_next;
int gx_citro_probe_result(unsigned retrace, int* content, uint8_t sig[GX_CITRO_SIG_N])
{
    for (int i = 0; i < PROBE_KEEP; i++) {
        if (g_probe_res[i].retrace != retrace) continue;
        __sync_synchronize();
        if (content) *content = g_probe_res[i].content;
        if (sig) memcpy(sig, g_probe_res[i].sig, GX_CITRO_SIG_N);
        __sync_synchronize();
        return g_probe_res[i].retrace == retrace;
    }
    return 0;
}
int gx_citro_probe_content(unsigned retrace) { int c; return gx_citro_probe_result(retrace, &c, NULL) ? c : -1; }

static void probe_save(const char* what, const void* p, size_t n)
{
    if (!gx_citro_opt_probe_save) return;
    char path[96];
    mkdir("probe", 0777);
    snprintf(path, sizeof path, "probe/r%05u_%s.raw", g_probe_retrace, what);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fwrite(p, 1, n, f);
    fclose(f);
}
static uint8_t* lcd_newest(void);
static void probe_run(void)
{
    const int second = g_probe_req == 2;  /* the next frame: the other LCD buffer */
    g_probe_req = second ? 0 : 2;
    u16 fw, fh;
    uint8_t* fb = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, &fw, &fh);   /* RGB8 (BGR bytes), 240 per screen column */
    { uint8_t* const b = lcd_newest(); if (b) fb = b; }
    const size_t fbn = (size_t)fw * fh * 3;
    GSPGPU_InvalidateDataCache(fb, fbn);
    unsigned long long fsum = 0, flit = 0;
    for (size_t i = 0; i < (size_t)fw * fh; i++) { const uint8_t* q = fb + 3 * i; fsum += q[0] + q[1] + q[2]; flit += (q[0] > 16 || q[1] > 16 || q[2] > 16); }
    if (!second && fw && fh) {             /* content: not black, not the centre colour (240 per column: centre = col fh/2) */
        const uint8_t* c = fb + 3 * ((size_t)(fh / 2) * fw + fw / 2);
        unsigned n = 0;
        for (size_t i = 0; i < (size_t)fw * fh; i++) {
            const uint8_t* q = fb + 3 * i;
            n += (q[0] | q[1] | q[2]) && (q[0] != c[0] || q[1] != c[1] || q[2] != c[2]);
        }
        const unsigned slot = g_probe_next++ % PROBE_KEEP;
        g_probe_res[slot].retrace = ~0u;
        __sync_synchronize();
        g_probe_res[slot].content = (int)n;
        if (fw == 240 && (fh == 400 || fh == 800)) {     /* 400 columns of 240 pixels, or every second of 800 */
            const size_t step = fh / 400;
            for (unsigned bx = 0; bx < 40; bx++)
                for (unsigned by = 0; by < 24; by++) {
                    unsigned sum = 0;
                    for (unsigned x = 10 * bx; x < 10 * bx + 10; x++)
                        for (unsigned y = 10 * by; y < 10 * by + 10; y++) { const uint8_t* q = fb + 3 * ((size_t)x * step * 240 + y); sum += q[0] + q[1] + q[2]; }
                    g_probe_res[slot].sig[bx * 24 + by] = (uint8_t)(sum / 300);
                }
        } else memset(g_probe_res[slot].sig, 0, GX_CITRO_SIG_N);
        __sync_synchronize();
        g_probe_res[slot].retrace = g_probe_retrace;
    }
    probe_save(second ? "lcd1" : "lcd0", fb, fbn);
    const double lit = (fw && fh) ? 100.0 * flit / ((double)fw * fh) : 0.0;
    sync_stats();
    printf("3DS: retrace %u, GPU probe: top LCD buffer %s %p mean %.0f lit %.1f%% | last frame (merge %d) %u GX draws, %u GPU draws, "
           "%u GPU transform draws, %u KB commands, %u copies, %u presents, %u draws dropped | total frames drawn %llu skipped %llu, vbo full %llu, index buffer full %llu, "
           "quads dropped %llu, cmdbuf full %llu, tex alloc failed %llu | peak since last probe %u of %u vertices, %u of %u indices, "
           "%llu base moves\n",
           g_probe_retrace, second ? "B" : "A", fb, (fw && fh) ? (double)fsum / (3.0 * fw * fh) : 0.0, lit,
           C.lf_merge, C.lf_draws, C.lf_gpu, C.lf_xf, C.lf_cmd * 4 / 1024, C.lf_copies, C.lf_presents, C.lf_dropped, (unsigned long long)C.st.frames_drawn,
           (unsigned long long)C.st.frames_skipped, (unsigned long long)C.st.vbo_full, (unsigned long long)C.st.idx_full,
           (unsigned long long)C.st.quads_dropped, (unsigned long long)C.st.cmdbuf_full, (unsigned long long)C.st.tex_alloc_failed,
           C.batch.peak_v, (unsigned)VBO_VERTS, C.batch.peak_i, (unsigned)IBO_INDICES, (unsigned long long)C.st.rebases);
    if (second) C.batch.peak_v = C.batch.peak_i = 0;
    /* no fflush here: this is the GX thread, main.c flushes the log */
    /* VRAM (EFB, copy targets, top target) cannot be read here: Azahar maps no VRAM for CPU reads (run 15: 908426
       "unmapped Read8 @ 0x1F..."), and copying it to linear memory with C3D_SyncTextureCopy inside the frame did
       nothing and overflowed the GX command queue (run 16: svcBreak in gxCmdQueueAdd). The LCD buffers are enough. */
    (void)second;
}


static inline u32 rgba32(const uint8_t c[4]) { return (u32)c[0] | (u32)c[1] << 8 | (u32)c[2] << 16 | (u32)c[3] << 24; }

/* neutral clip space (the last XFB rectangle = -1..1, y up) -> EFB render target NDC (whole EFB, row 0 at +1) */
static void efb_matrix(void)
{
    const float ax = (float)C.rect_w / EFB_W, bx = (2.0f * C.rect_x + C.rect_w) / EFB_W - 1.0f;
    float ay = (float)C.rect_h / EFB_H, by = 1.0f - (2.0f * C.rect_y + C.rect_h) / EFB_H;
    if (EFB_FLIP_T) { ay = -ay; by = -by; }
    Mtx_Zeros(&C.efb_mtx);
    C.efb_mtx.r[0].x = ax; C.efb_mtx.r[0].w = bx;
    C.efb_mtx.r[1].y = ay; C.efb_mtx.r[1].w = by;
    C.efb_mtx.r[2].z = gx_z_scale(zmode());   /* depth pulled inside the clip volume and reversed (gx_zrange.h) */
    C.efb_mtx.r[2].w = gx_z_off(zmode());
    C.efb_mtx.r[3].w = 1.0f;
    for (int r = 0; r < 4; r++) {
        C.efb_proj[r][0] = C.efb_mtx.r[r].x; C.efb_proj[r][1] = C.efb_mtx.r[r].y;
        C.efb_proj[r][2] = C.efb_mtx.r[r].z; C.efb_proj[r][3] = C.efb_mtx.r[r].w;
    }
}

/* EFB pixel -> EFB texture coordinate / EFB target NDC */
static int efb_pix_w(void) { return gx_citro_opt_efbfull ? EFB_TEX : gxr_width(C.res_now); }
static int efb_pix_h(void) { return gx_citro_opt_efbfull ? EFB_TEX : EFB_PIX_H; }
static float efb_s(float x) { return x / EFB_W * ((float)efb_pix_w() / EFB_TEX); }
static float efb_row(float y) { return (EFB_FLIP_T ? y / EFB_H : 1.0f - y / EFB_H) * (float)efb_pix_h(); }      /* row of the target, 0 at the bottom */
static float efb_ndc_x(float x) { return 2.0f * x / EFB_W - 1.0f; }
static float efb_ndc_y(float y) { return EFB_FLIP_T ? 2.0f * y / EFB_H - 1.0f : 1.0f - 2.0f * y / EFB_H; }

static int cmdbuf_low(void)               /* stop drawing before the command buffer overflows */
{
    u32 *addr, size, off;
    GPUCMD_GetBuffer(&addr, &size, &off);
    if (off + 4096 > size) { C.st.cmdbuf_full++; return 1; }
    return 0;
}

/* a screen-aligned quad (triangle strip): positions x0,y0 (first corner) .. x1,y1, texcoords s0,t0 .. s1,t1.
   Drawn with the GPU state set by the caller (who flushed the pending draws before setting it). */
static void quad(float x0, float y0, float x1, float y1, float z, float s0, float t0, float s1, float t1)
{
    WiiPicaVtx v[4];
    const float px[4] = { x0, x1, x0, x1 }, py[4] = { y0, y0, y1, y1 }, ps[4] = { s0, s1, s0, s1 }, pt[4] = { t0, t0, t1, t1 };
    for (int i = 0; i < 4; i++) {
        memset(&v[i], 0, sizeof v[i]);
        v[i].pos[0] = px[i]; v[i].pos[1] = py[i]; v[i].pos[2] = z; v[i].pos[3] = 1.0f;
        memset(v[i].col, 255, 4);
        v[i].tc[0][0] = ps[i]; v[i].tc[0][1] = pt[i];
    }
    wii_gx_batch_quad(&C.batch, v);
}

/* the EFB rectangle ex0,ey0 .. ex1,ey1 (corners in the order of quad's) as a quad: in two parts where one texture does not reach (gx_efbwin.h).
 * The caller has set everything but the texture */
static void bind_linear_clamped(C3D_Tex* t);
static void efb_quad(float x0, float y0, float x1, float y1, float z, float ex0, float ey0, float ex1, float ey1)
{
    const float a = efb_row(ey0), b = efb_row(ey1), ky = (y1 - y0) / (b - a);
    GxWin w[2];
    const int full = gx_citro_opt_efbfull, n = full ? 1 : gxw_parts(efb_pix_h(), a < b ? a : b, a < b ? b : a, w), rows = full ? EFB_TEX : GXW_ROWS;
    if (full) { w[0].first = 0; w[0].lo = a < b ? a : b; w[0].hi = a < b ? b : a; }
    for (int i = 0; i < n; i++) {
        const float va = a < b ? w[i].lo : w[i].hi, vb = a < b ? w[i].hi : w[i].lo;
        bind_linear_clamped(&C.efb_tex[w[i].first != 0]);
        quad(x0, va == a ? y0 : y0 + (va - a) * ky, x1, vb == b ? y1 : y0 + (vb - a) * ky, z, efb_s(ex0), gxw_t(va, w[i].first, rows), efb_s(ex1), gxw_t(vb, w[i].first, rows));
    }
}

/* combiner = one stage: REPLACE texture 0 (tex != NULL) or the constant rgba; the others pass it through */
static void simple_env(int textured, u32 rgba)
{
    for (int i = 0; i < 6; i++) {
        C3D_TexEnv* e = C3D_GetTexEnv(i);
        C3D_TexEnvInit(e);
        if (i == 0) {
            C3D_TexEnvSrc(e, C3D_Both, textured ? GPU_TEXTURE0 : GPU_CONSTANT, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
            C3D_TexEnvFunc(e, C3D_Both, GPU_REPLACE);
            C3D_TexEnvColor(e, rgba);
        }
    }
    C3D_TexEnvBufUpdate(C3D_Both, 0);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    C3D_CullFace(GPU_CULL_NONE);
    C.state_valid = 0;
}

static void bind_linear_clamped(C3D_Tex* t)
{
    C3D_TexSetFilter(t, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(t, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    C3D_TexBind(0, t);                    /* every bind clears the GPU texture cache (citro3d base.c) */
    C3D_TexBind(1, &C.dummy);
    C3D_TexBind(2, &C.dummy);
}

static void draw_on_efb(void)
{
    C3D_FrameDrawOn(C.efb);               /* sets the whole target as the viewport */
    C3D_SetViewport(0, 0, (u32)efb_pix_w(), (u32)efb_pix_h());
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, C.loc.proj, &C.efb_mtx);
}

static void flush_free(CTex** list)
{
    while (*list) {
        CTex* t = *list;
        *list = t->next_free;
        if (t->rt) { t->next_free = C.rt_pool; C.rt_pool = t; continue; }   /* deleting needs !inFrame */
        if (t->tex.data) C3D_TexDelete(&t->tex);
        free(t->px);
        free(t);
    }
}

/* ---------------------------------------------------------------- backend */
/* C3D_FrameBegin, waiting a bounded time for the GPU to finish the last frame (hw_pick.h). 0: it did not. */
#define GPU_STUCK_MS 1500.0               /* less than gx_variant.h GXV_SETTLE + GXV_LATE retraces */
static volatile int g_gpu_stuck;
int gx_citro_gpu_stuck(void) { return g_gpu_stuck; }
static int c3d_begin(void)                /* --gx-fake-stop N: after N drawn frames as if the GPU had stopped (tests) */
{
    if (gx_citro_opt_fake_stop && C.st.frames_drawn >= gx_citro_opt_fake_stop) return 0;
    return C3D_FrameBegin(C3D_FRAME_NONBLOCK);
}
/* ---- The GPU works while the GX thread still decodes the frame (gx_stream.h) ----
 * citro3d's command queue runs from the frame's begin on and stream_split() adds what is in the command buffer. A frame may begin while
 * the GPU still draws the last one (gx_frames.h): citro3d itself knows one command buffer and waits in C3D_FrameBegin until it is free,
 * so its frame is not ended after a picture. It goes on over many, the vertices, indices and commands of ours go into two sets of
 * buffers in turn, and only when the GPU has nothing to do (or its queue, made larger here, is nearly full) C3D_FrameEnd and
 * C3D_FrameBegin start the queue anew. What C3D_FrameEnd does for a picture is done here: the memory its lists read is written back from
 * the CPU caches (stream_split), the picture goes to the screen buffer, the buffers are swapped when it is there (GSP's PPF event: at that
 * time libctru has already counted the command in the queue's lastEntry), the GPU's time is measured.
 * Uses the inside of libcitro3d 1.7.1 (renderqueue.o, base.o disassembled): __C3D_Context = command queue, +20 command buffer,
 * +24 its words, +32 flags (2 = something was drawn: C3Di_SplitFrame then flushes the GPU's frame buffer cache at the list's
 * end), and of libctru (gxqueue.o, gspgpu.o). gx_citro_init checks them; if they are not what is expected, nothing is streamed. */
extern uint8_t __C3D_Context[];
#define CTX_QUEUE ((gxCmdQueue_s*)(void*)__C3D_Context)
#define CTX_CMDBUF (*(u32* const*)(void*)(__C3D_Context + 20))
#define CTX_CMDWORDS (*(const u32*)(void*)(__C3D_Context + 24))
#define CTX_FLAGS (*(u32*)(void*)(__C3D_Context + 32))
/* Commands between two C3D_FrameBegin at most (citro3d: 32); 10 - 40 a frame. The queue is a list, not a ring: only when the GPU has done all
 * of it can it start anew. With 4096 (up to CIA 42) it was full every 100 - 150 pictures and the next one had to wait for the GPU, or was left
 * out: 4 - 6 times in 10 s on the 2DS. Now it starts anew whenever the GPU happens to be done, and there is room for 15 s where it never is. */
#define QUEUE_ENTRIES 32768u              /* (16 bits in libctru) */
#define QUEUE_AGAIN 1024u                 /* ... started anew from here on, if nothing is under way */
#define QUEUE_SPARE 256u                  /* ... a frame is not begun with fewer left */
#define SLOTS 2
static struct {
    int ok, on, linked;                   /* can be used / this frame / the top target has citro3d's own transfer */
    int open;                             /* citro3d's frame goes on after the last picture */
    unsigned draws, lists;                /* GPU draws since the last list / lists of this frame */
    unsigned vbo, ibo;                    /* vertices / indices of the batch already written back */
    void (*cb)(gxCmdQueue_s*);            /* citro3d's queue callback */
    GxFrames f;                           /* the pictures on their way */
    volatile u32 run, busy;               /* system ticks: the GPU got work after a pause; worked since the last picture */
    volatile u32 done[GXF_RING], gpu[GXF_RING];       /* picture n % GXF_RING: when it was finished, how long the GPU worked for it */
    u32 first[GXF_RING], end[GXF_RING];   /* ... its first list, its end on this thread */
    u8 res[GXF_RING];                     /* ... the level it was drawn at (gx_res.h) */
    u8 gxp[GXF_RING];                     /* ... what was left out (gx_probe.h) */
    u32 seen;                             /* pictures already in the statistics */
    u32 span;                             /* ticks the last finished one took on the GPU, pauses included */
    struct { WiiPicaVtx* vbo; uint16_t* ibo; u32* cmd; } slot[SLOTS];
    u32* cmd;                             /* start of this frame's commands */
    u8* lcd[GXS_BUFS];                    /* the screen buffers: libctru's two, then ours. lcd_n: without gx_show.h the one the next picture goes to */
    unsigned lcd_n; int lcd_set;
    int pace;                             /* gx_show.h decides (all buffers are there) */
    GxShow show; LightLock show_lock;     /* the GX thread takes a buffer, libctru's GSP thread does the rest */
    unsigned swap, fresh; u32 lcd_mode;   /* fresh: without gx_show.h, pictures handed over since the last refresh */
    GxsClock clock; volatile u32 vi_ns;   /* the screen's period; the game's (0: not known, the Wii's) */
} S;
static GxProbe g_gxp;
static unsigned g_gxp_now;              /* this picture's variant (gxp_next) */
static volatile int g_gxp_want;
static void lcd_hand(int b)               /* GSP thread: the screen takes it at its next refresh */
{
    if (b < 0) return;
    S.swap ^= 1u;
    gspPresentBuffer(GSP_SCREEN_TOP, S.swap, S.lcd[b], S.lcd[b], SCREEN_H * 3, S.lcd_mode);
}
static uint8_t* lcd_newest(void) { return S.pace && S.on && S.show.newest >= 0 ? S.lcd[S.show.newest] : NULL; }     /* everything is finished: the last picture */
static double now_ms(void) { return (double)svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000.0); }
static void stream_refresh(void* u)       /* GSP thread: a refresh of the top screen has begun */
{
    (void)u;
    gxs_clock(&S.clock, wii_irq_now_ns());
    if (!S.pace) {                        /* shown when finished (CIA 42): only counted, for the comparison */
        if (!S.fresh) { S.show.held++; return; }
        if (S.f.shown > S.fresh) S.show.stay[S.show.held < 3 ? S.show.held : 3]++;
        S.show.unseen += S.fresh - 1u; S.fresh = 0; S.show.held = 0;
        return;
    }
    if (S.on) {
        LightLock_Lock(&S.show_lock);
        const int was = S.show.shown, b = gxs_refresh(&S.show, now_ms(), gspIsPresentPending(GSP_SCREEN_TOP));
        if (S.show.shown != was) gx_citro_frames_shown++;
        LightLock_Unlock(&S.show_lock);
        lcd_hand(b);
    }
    S.vi_ns = (u32)gxs_period(&S.show, S.clock.period > 0 ? S.clock.period : GXS_NOMINAL_NS);
}
unsigned gx_citro_vi_ns(void) { return S.pace && gx_citro_opt_pace ? S.vi_ns : 0; }
/* --gx-slow-gpu MS (test): every picture takes the GPU at least that long. Azahar draws a list the moment it is handed over: a second frame
 * on its way, and what is overwritten too early, never happens there. Here all commands go into a queue of their own first, a thread
 * hands them to citro3d's, one picture every MS. */
static struct { gxCmdQueue_s q; LightLock lock; volatile unsigned moved; u32 next; Thread th; } g_slow;
static unsigned queue_added(void) { return g_slow.th ? g_slow.q.numEntries : CTX_QUEUE->numEntries; }
static int queue_idle(void) { return ((const volatile gxCmdQueue_s*)CTX_QUEUE)->lastEntry >= queue_added(); }
static int all_done(void) { return queue_idle() && !gxf_waiting(&S.f); }
static void stream_picture(void* u)       /* libctru's GSP thread, PPF: the GPU has copied something */
{
    (void)u;
    uint32_t n;
    while (gxf_show(&S.f, CTX_QUEUE->lastEntry, &n)) {
        const u32 now = (u32)svcGetSystemTick();
        S.done[n % GXF_RING] = now;
        S.gpu[n % GXF_RING] = S.busy + (now - S.run); S.busy = 0; S.run = now;
        if (S.pace) {
            LightLock_Lock(&S.show_lock);
            const int b = gxs_ready(&S.show, now_ms());
            LightLock_Unlock(&S.show_lock);
            lcd_hand(b);
        } else { gfxScreenSwapBuffers(GFX_TOP, false); S.fresh++; }
        gxf_shown(&S.f);
    }
}
static void stream_done(gxCmdQueue_s* q)  /* the same thread, before that: the GPU has finished everything it was given */
{
    const u32 now = (u32)svcGetSystemTick();
    S.busy += now - S.run; S.run = now;
    if (S.cb) S.cb(q);
}
static void pace_init(void)               /* the first frame in parts (main.c's start-up test keeps them off before that) */
{
    const size_t bytes = (size_t)SCREEN_H * SCREEN_W * 3;
    int all = 1;
    for (unsigned i = 2; i < GXS_BUFS; i++) {
        if ((S.lcd[i] = linearAlloc(bytes))) { memset(S.lcd[i], 0, bytes); GSPGPU_FlushDataCache(S.lcd[i], bytes); }
        else all = 0;
    }
    if (!all) for (unsigned i = 2; i < GXS_BUFS; i++) { if (S.lcd[i]) linearFree(S.lcd[i]); S.lcd[i] = NULL; }
    S.lcd_mode = GSP_BGR8_OES | (gx_citro_opt_wide ? 0 : BIT(6)) | 1u << 8;      /* what libctru's gfxScreenSwapBuffers writes for this format */
    S.vi_ns = (u32)GXS_NOMINAL_NS;
    S.pace = all;
    printf("3DS: GX pictures: %s\n", all ? "one a refresh, the game's clock follows the screen" : "no memory for the buffers, shown when finished");
}
static void stream_init(void)             /* the first frame has just begun: only C3D_FrameBegin gives libctru the command buffer */
{
    u32 *cb, n, o;
    gxCmdQueue_s* const q = CTX_QUEUE;
    GPUCMD_GetBuffer(&cb, &n, &o);
    S.linked = 1;
    S.ok = CTX_CMDBUF == cb && CTX_CMDWORDS == CMDBUF_BYTES / 4 && n == CMDBUF_BYTES / 4 && !(CTX_FLAGS & 2u) && q->maxEntries >= 32 && q->entries && all_done();
    printf("3DS: GX frame in parts: %s (command buffer %p %p, %u %u words, flags 0x%X, queue %u entries, callback %p)\n", S.ok ? "possible" : "NOT possible, citro3d is not the one expected",
           (void*)CTX_CMDBUF, (void*)cb, (unsigned)CTX_CMDWORDS, (unsigned)n, (unsigned)CTX_FLAGS, (unsigned)q->maxEntries, (void*)q->callback);
    if (!S.ok) return;
    LightLock_Init(&S.show_lock); gxs_init(&S.show);
    gspSetEventCallback(GSPGPU_EVENT_VBlank0, stream_refresh, NULL, false);          /* (citro3d only counts there, for its own frame rate) */
    S.cb = q->callback;
    S.run = (u32)svcGetSystemTick();      /* (from 0 the first picture took "6600 ms") */
    gxCmdQueueSetCallback(q, stream_done, q->user);
    gspSetEventCallback(GSPGPU_EVENT_PPF, stream_picture, NULL, false);
    S.slot[0].vbo = C.vbo; S.slot[0].ibo = C.ibo; S.slot[0].cmd = CTX_CMDBUF;
    gxCmdEntry_s* const more = linearAlloc(QUEUE_ENTRIES * sizeof *more); /* the queue is empty and stopped */
    S.slot[1].vbo = linearAlloc(VBO_BYTES); S.slot[1].ibo = linearAlloc(IBO_INDICES * sizeof(uint16_t)); S.slot[1].cmd = linearAlloc(CMDBUF_BYTES);
    if (more && S.slot[1].vbo && S.slot[1].ibo && S.slot[1].cmd) { q->entries = more; q->maxEntries = QUEUE_ENTRIES; }       /* (citro3d's own array stays) */
    else {
        if (more) linearFree(more);
        if (S.slot[1].vbo) linearFree(S.slot[1].vbo);
        if (S.slot[1].ibo) linearFree(S.slot[1].ibo);
        if (S.slot[1].cmd) linearFree(S.slot[1].cmd);
        memset(&S.slot[1], 0, sizeof S.slot[1]);
        printf("3DS: GX: no memory for a second frame on its way\n");
    }
}
static void slow_main(void* u)
{
    (void)u;
    for (;;) {
        svcSleepThread(300 * 1000);
        LightLock_Lock(&g_slow.lock);
        while (g_slow.moved < g_slow.q.numEntries) {
            const u32 now = (u32)svcGetSystemTick();
            if ((int32_t)(now - g_slow.next) < 0) break;
            const uint32_t n = g_slow.moved + 1u, first = S.f.shown;
            int pic = 0;
            for (uint32_t k = first; k != S.f.sent; k++) pic |= S.f.at[k % GXF_RING] == n;
            gxCmdQueueAdd(CTX_QUEUE, &g_slow.q.entries[g_slow.moved]);
            g_slow.moved = n;
            if (pic) g_slow.next = now + gx_citro_opt_slow_gpu * (u32)(SYSCLOCK_ARM11 / 1000);
        }
        LightLock_Unlock(&g_slow.lock);
    }
}
static void slow_begin(void)              /* citro3d's queue has just been started anew, everything was done */
{
    if (!g_slow.th) {
        LightLock_Init(&g_slow.lock);
        if (!(g_slow.q.entries = linearAlloc(QUEUE_ENTRIES * sizeof(gxCmdEntry_s)))) return;
        g_slow.q.maxEntries = QUEUE_ENTRIES; g_slow.next = (u32)svcGetSystemTick();
        g_slow.th = threadCreate(slow_main, NULL, 16384, 0x18, 2, true);
        if (!g_slow.th) return;
        printf("3DS: GX: slow GPU, %u ms a picture (test)\n", gx_citro_opt_slow_gpu);
        GX_BindQueue(&g_slow.q);
    }
    LightLock_Lock(&g_slow.lock);
    g_slow.q.numEntries = 0; g_slow.moved = 0;
    LightLock_Unlock(&g_slow.lock);
}
static int two_ok(void) { return S.slot[1].vbo && gx_citro_opt_two && gx_citro_opt_stream; }
/* C3D_FrameBegin has just succeeded (the queue is empty and stopped, the screen shows the last picture), or citro3d's frame goes on */
static void stream_begin(void)
{
    static int first = 1;
    if (first) { first = 0; stream_init(); }
    if (!S.open) {
        const int want = S.ok && gx_citro_opt_stream;
        if (want == S.linked) {           /* main.c's start-up test switches while the game runs */
            C3D_RenderTargetSetOutput(want ? NULL : C.top, GFX_TOP, GFX_LEFT, want ? 0 : DISPLAY_FLAGS);
            S.linked = !want;
            svcSleepThread(2000 * 1000);  /* citro3d's own swap of the last picture can be a moment behind the queue */
        }
        S.on = want;
        if (!want) S.lcd_set = 0;         /* citro3d shows its pictures in libctru's two */
        if (want) {
            static int tried;
            if (!tried && gx_citro_opt_pace) { tried = 1; pace_init(); }
            if (!S.lcd_set) {             /* (with gx_show.h pictures may still wait for their refresh when the queue starts anew) */
                S.lcd[0] = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL);      /* the one not on the screen */
                gfxSetDoubleBuffering(GFX_TOP, false);                            /* only changes which one the next call names */
                S.lcd[1] = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL);
                gfxSetDoubleBuffering(GFX_TOP, true);
                S.lcd_n = 0; S.swap = 0;
                LightLock_Lock(&S.show_lock);
                const GxShow was = S.show;
                gxs_init(&S.show); S.show.shown = 1; S.show.st[1] = GXS_SHOWN;
                memcpy(S.show.stay, was.stay, sizeof was.stay); S.show.unseen = was.unseen;
                LightLock_Unlock(&S.show_lock);
                S.lcd_set = S.pace;
            }
            if (gx_citro_opt_slow_gpu && S.slot[1].vbo) slow_begin();
            gxCmdQueueRun(CTX_QUEUE);
            S.open = 1;
        }
    }
    S.draws = S.lists = S.vbo = S.ibo = 0;
    const unsigned k = S.on && S.slot[1].vbo ? gxf_slot(&S.f) : 0;
    if (S.ok) {
        C.batch.vbo = S.slot[k].vbo; C.batch.ibo = S.slot[k].ibo; S.cmd = S.slot[k].cmd;
        if (S.on) GPUCMD_SetBuffer(S.cmd, CMDBUF_BYTES / 4, 0);
    }
}
static void write_back(const void* p, u32 bytes) { if (bytes) { GSPGPU_FlushDataCache(p, bytes); C.st.flush_bytes += bytes; } }
static uint8_t* g_vc_pool;
static u32* cmd_ptr(void) { u32 *b, n, o; GPUCMD_GetBuffer(&b, &n, &o); return b + o; }
static void stream_split(void)            /* the command buffer's contents to the GPU */
{
    u32 *cb, n, o;
    if (!S.on) return;
    GPUCMD_GetBuffer(&cb, &n, &o);
    if (!o) return;
    /* what its draws read (textures: be_tex_upload; the list itself: GX_CMDLIST_FLUSH) */
    write_back(C.batch.vbo + S.vbo, (C.batch.vbo_used - S.vbo) * (u32)sizeof(WiiPicaVtx)); S.vbo = C.batch.vbo_used;
    write_back(C.batch.ibo + S.ibo, (C.batch.ibo_used - S.ibo) * (u32)sizeof(uint16_t)); S.ibo = C.batch.ibo_used;
    if (g_vc_pool) {
        uint32_t r[8][2];
        const unsigned k = wii_gx_vc_written(r, 8);
        for (unsigned i = 0; i < k; i++) write_back(g_vc_pool + r[i][0], r[i][1]);
    }
    S.draws = 0;
    const u32 now = (u32)svcGetSystemTick();
    if (queue_idle()) S.run = now;
    if (!S.lists++) S.first[S.f.sent % GXF_RING] = now;
    C3D_FrameSplit(GX_CMDLIST_FLUSH);
    C.st.lists++;
}
static inline void stream_draw(void)      /* after a GPU draw: time for the next list? */
{
    if (S.on && gx_split_due(++S.draws, S.lists, queue_idle(), gx_citro_opt_stream == 2)) stream_split();
}
static GxOrder* g_order;                  /* --gx-order-check: the order of the frame's commands (gx_order.h) */
static void order_check(void)
{
    static const char* const nm[GX_ORDER_KINDS] = {"target changed or cache emptied before the write-back", "list ends before the write-back", "old texels of a copy", "a draw reads its own target", "unreadable"};
    if (!g_order && !(g_order = calloc(1, sizeof *g_order))) return;
    uint64_t was[GX_ORDER_KINDS]; memcpy(was, g_order->bad, sizeof was);
    gx_order_run(g_order, (const uint32_t*)S.cmd, (const uint32_t*)cmd_ptr());
    for (int k = 0; k < GX_ORDER_KINDS; k++) {
        if (g_order->bad[k] && !was[k]) printf("gx order: first fault, draw %llu: %s\n", (unsigned long long)g_order->first[k], nm[k]);
        C.st.order_bad += g_order->bad[k] - was[k];
    }
    C.st.order_lists = g_order->lists; C.st.order_draws = g_order->draws;
}
static void stream_end(void)              /* the picture is drawn: it goes to the screen buffer, stream_picture shows it */
{
    stream_split();
    if (gx_citro_opt_order_check) order_check();
    const u32 now = (u32)svcGetSystemTick();
    if (queue_idle()) S.run = now;
    S.end[S.f.sent % GXF_RING] = now;
    S.res[S.f.sent % GXF_RING] = (u8)C.res_now;
    S.gxp[S.f.sent % GXF_RING] = (u8)g_gxp_now;
    unsigned to = S.lcd_n;
    if (S.pace) {
        LightLock_Lock(&S.show_lock);
        const int b = gxs_take(&S.show);
        LightLock_Unlock(&S.show_lock);
        to = b < 0 ? 0 : (unsigned)b;     /* (never: two pictures on their way at most, test_gx_show.c) */
    }
    gxf_send(&S.f, queue_added() + 1u);
    GX_DisplayTransfer((u32*)C.top->frameBuf.colorBuf, GX_BUFFER_DIM(SCREEN_H, SCREEN_W), (u32*)(void*)S.lcd[to], GX_BUFFER_DIM(SCREEN_H, SCREEN_W), DISPLAY_FLAGS);
    S.lcd_n ^= 1u;
}

/* ms the game is behind its next retrace (negative: early); 0 before the first one */
static double game_late(void)
{
    uint64_t a, b;
    do { a = *(volatile uint64_t*)&wii_irq_vi.next_ns; b = *(volatile uint64_t*)&wii_irq_vi.next_ns; } while (a != b);     /* the game's thread writes it */
    if (!a) return 0;
    const double l = (double)(int64_t)(wii_irq_now_ns() - a) / 1e6;
    return l < -100 || l > 1000 ? 0 : l;
}
static void sync_stats(void)
{
    C.st.vbo_full = C.batch.dropped_vbo;
    C.st.idx_full = C.batch.dropped_ibo;
    C.st.quads_dropped = C.batch.dropped_quads;
    C.st.rebases = C.batch.rebases;
    for (int i = 0; i < 4; i++) C.st.stay[i] = S.show.stay[i];
    C.st.unseen = S.show.unseen; C.st.slack_ms = S.show.slack; C.st.lcd_hz = S.clock.period > 0 ? 1e9 / S.clock.period : 0; C.st.vi_hz = S.vi_ns ? 1e9 / S.vi_ns : 0;
}
static double game_held(void)             /* ms the game waited for this thread since the last call */
{
    static uint64_t last;
    const uint64_t t = wii_gxthread_stats()->sync_ticks, d = t - last;
    last = t;
    return (double)d / (SYSCLOCK_ARM11 / 1000.0);
}
unsigned gx_citro_opt_measure_at;
void gx_citro_measure(void) { g_gxp_want = 1; }       /* any thread */
static void gxp_report(void)
{
    printf("3DS: GPU time of this scene (%d x %d, ms a picture):", efb_pix_w(), efb_pix_h());
    for (int k = 0; k < GXP_KINDS; k++) printf("%s %s %.2f", k ? "," : "", gxp_name[k], gxp_mean(&g_gxp, k));
    printf(" (%u of %u pictures)\n", g_gxp.n[0] + g_gxp.n[1] + g_gxp.n[2] + g_gxp.n[3] + g_gxp.n[4] + g_gxp.n[5], GXP_TOTAL / GXP_RUN * (GXP_RUN - GXP_SKIP));
}
static void res_picture(double ms, int level)      /* a finished one: how wide will the next be (gx_res.h; res_apply at its begin) */
{
    C.st.res_ms[level] += ms; C.st.res_n[level]++;
    if (!gx_citro_opt_res && !gx_citro_opt_efbfull) gxr_picture(&g_res, (float)ms, level);
    C.st.res_ups = g_res.ups; C.st.res_downs = g_res.downs; C.st.res_cost = g_res.cost;
}
static void frame_stats(void)             /* the pictures finished since the last call */
{
    const double ms = SYSCLOCK_ARM11 / 1000.0;
    const u32 shown = __atomic_load_n(&S.f.shown, __ATOMIC_ACQUIRE);
    for (; S.seen != shown; S.seen++) {
        const unsigned k = S.seen % GXF_RING, b = (S.seen - 1u) % GXF_RING;
        const u32 at = S.seen && (int32_t)(S.done[b] - S.first[k]) > 0 ? S.done[b] : S.first[k];      /* the GPU came to it */
        const int32_t tail = (int32_t)(S.done[k] - S.end[k]);
        const double g = (double)S.gpu[k] / ms;
        S.span = S.done[k] - at;
        C.st.span_ms += (double)S.span / ms; C.st.tail_ms += tail > 0 ? (double)tail / ms : 0; C.st.streamed++;
        C.st.gpu_ms += g; C.st.gpu_n++;
        if (g > C.st.gpu_ms_max) C.st.gpu_ms_max = g;
        if (S.gxp[k]) gxp_time(&g_gxp, S.gxp[k], g);         /* (not for the choice of the width) */
        else res_picture(g, S.res[k]);
    }
}
/* A copy found no memory: would deleting the pool's targets help? It costs a wait for the GPU: only if there are any, and not again within
 * 60 frames (in World 2 every frame waited, 2DS log of CIA 44) */
static int trim_worth(void)
{
    static uint64_t last; static int any;
    int have = C.rt_pool != NULL;
    for (const CTex* t = C.free_now; t && !have; t = t->next_free) have = t->rt != NULL;
    for (const CTex* t = C.free_later; t && !have; t = t->next_free) have = t->rt != NULL;
    if (!have || (any && C.st.frames_drawn - last < 60)) return 0;
    any = 1; last = C.st.frames_drawn;
    return 1;
}
static void trim_pool(void)               /* outside a citro3d frame: C3D_RenderTargetDelete waits for the GPU (rare) */
{
    while (C.rt_pool) {
        CTex* p = C.rt_pool; C.rt_pool = p->next_free;
        C3D_RenderTargetDelete(p->rt);
        C3D_TexDelete(&p->tex);
        free(p->px);
        free(p);
        C.st.rt_deleted++;
    }
    C.trim_pool = 0;
}
static void use_check(void);
static void px_take(void);
static int gpu_begin_(void)
{
    const double ms = SYSCLOCK_ARM11 / 1000.0;
    const u64 t0 = svcGetSystemTick();
    const double since = (double)(t0 - C.fe_end) / ms, late = game_late(), held = game_held();
    const int fake = gx_citro_opt_fake_stop && C.st.frames_drawn >= gx_citro_opt_fake_stop;
    /* everything must be finished: --gx-one-frame, the vertex pool is emptied, a probe reads the screen, targets are deleted, the queue is full */
    const int alone = !two_ok() || wii_gx_want_idle || g_probe_req || C.trim_pool || queue_added() + QUEUE_SPARE > CTX_QUEUE->maxEntries;
    int ok = 0;
    int busy = !S.ok ? !(ok = c3d_begin()) : fake || (S.open && !alone ? gxf_waiting(&S.f) > 1 : !all_done());
    if (busy && C.fe_end && since > GPU_STUCK_MS) {
        /* the GPU got this frame GPU_STUCK_MS ago and is not done: it stopped (hardware run 7; a frame takes < 100 ms).
           No more waiting then; main.c tells it (gx_citro_gpu_stuck) */
        g_gpu_stuck = 1;
        return 0;
    }
    double left = -1;                     /* ms until the picture it waits for is there */
    if (busy && S.ok && S.f.shown) {
        const u32 n = S.f.shown, now = (u32)t0, w = gxf_waiting(&S.f);
        frame_stats();
        if (w && S.span) left = gxf_left((double)(u32)(now - S.first[n % GXF_RING]) / ms, (double)(u32)(now - S.done[(n - 1u) % GXF_RING]) / ms, (double)S.span / ms, w > 1 && alone);
    } else if (busy && !S.ok && C.tail_ms >= 0) left = C.tail_ms - since;
    double cap = ok ? 0 : wii_gx_must_draw ? GX_MUST_WAIT : gx_frame_wait(late, busy, left, held, C.row, gx_citro_opt_wait);
    if (cap < 0) { if (busy) C.st.gpu_timeouts++; else C.st.late_skips++; return 0; }
    if (!ok) {
        double w = 0;
        if (cap < 1) cap = 1;             /* not busy: only its last interrupt can still be on the way */
        for (;;) {
            if (S.open) ok = !fake && (alone ? all_done() : gxf_waiting(&S.f) <= 1);
            else ok = !(S.ok && !all_done()) && c3d_begin();
            if (ok || w >= cap) break;
            svcSleepThread(200 * 1000); w = (double)(svcGetSystemTick() - t0) / ms;
        }
        if (busy) C.st.gpu_wait_ms += w;
        if (!ok) { C.st.gpu_timeouts++; return 0; }
    }
    if (busy) C.st.gpu_waits++; else C.st.gpu_ready++;
    g_gpu_stuck = 0;
    if (S.ok) frame_stats();
    if (C.fe_end && !S.on) {              /* the frame that just finished */
        const double g = C.tail_ms = C3D_GetDrawingTime();
        C.st.gpu_ms += g; C.st.gpu_n++;
        if (g > C.st.gpu_ms_max) C.st.gpu_ms_max = g;
        res_picture(g, C.res_now);
    }
    px_take();
    if (gx_citro_opt_use_check) use_check();
    if (S.open) {
        if (gxf_waiting(&S.f)) C.st.overlapped++;
        else if (alone || (queue_idle() && queue_added() > QUEUE_AGAIN)) {       /* the queue starts anew */
            const u64 t1 = svcGetSystemTick();
            C3D_FrameEnd(GX_CMDLIST_FLUSH);       /* nothing left for it to queue */
            S.open = 0;
            if (C.trim_pool) trim_pool();
            while (!(ok = C3D_FrameBegin(C3D_FRAME_NONBLOCK)) && (double)(svcGetSystemTick() - t1) / ms < GX_MUST_WAIT) svcSleepThread(200 * 1000);
            C.st.drains++; C.st.drains_full += alone; C.st.drain_ms += (double)(svcGetSystemTick() - t1) / ms;
            if (!ok) { g_gpu_stuck = 1; return 0; }
        }
    }
    return 1;
}
static int gpu_begin(void)
{
    const u64 t = svcGetSystemTick();
    const int r = gpu_begin_();
    C.st.begin_ticks += svcGetSystemTick() - t;
    return r;
}

/* --gx-use-check: vertices, indices, textures and commands a frame's draws read are summed up at the draw and again when the GPU has
 * finished the frame. A difference = something was changed that the GPU could still have been reading (Azahar draws at once: it never
 * shows this on the screen) */
#define USE_MOST 6000u
static struct Use { const void* p; u32 n, sum; const char* what; } *g_use[2];
static unsigned g_nuse[2], g_use_pic[2];
static u32 use_sum(const void* p, u32 n) { const u32* w = p; u32 h = n; for (u32 i = 0; i < n / 4; i += n > 4096 ? 13 : 1) h = (h ^ w[i]) * 16777619u; return h; }
static void use_note(const char* what, const void* p, u32 n)
{
    const unsigned k = S.f.sent & 1;
    if (!g_use[k] && !(g_use[k] = malloc(USE_MOST * sizeof **g_use))) return;
    if (g_use_pic[k] != S.f.sent) { g_use_pic[k] = S.f.sent; g_nuse[k] = 0; }
    if (!p || !n || g_nuse[k] >= USE_MOST) return;
    for (unsigned i = g_nuse[k] > 64 ? g_nuse[k] - 64 : 0; i < g_nuse[k]; i++) if (g_use[k][i].p == p && g_use[k][i].n == n) return;
    g_use[k][g_nuse[k]++] = (struct Use){ p, n, use_sum(p, n), what };
}
static void use_check(void)               /* a frame begins: the frame two before this one is finished, its memory is about to be free */
{
    const unsigned k = S.f.sent & 1;
    if (!g_use[k] || S.f.sent - g_use_pic[k] != 2) return;
    for (unsigned i = 0; i < g_nuse[k]; i++) {
        const struct Use* q = &g_use[k][i];
        C.st.use_checked++;
        if (use_sum(q->p, q->n) != q->sum && C.st.use_bad++ < 24) printf("gx use: %s at %p, %u bytes, changed while its frame was on the GPU\n", q->what, q->p, (unsigned)q->n);
    }
    g_nuse[k] = 0;
}
static u32* g_chk_at;                     /* --gx-direct-check: how far the command buffer has been read */
static int be_frame_begin(void* u)
{
    (void)u;
    if (C.in_frame) return 1;
    static unsigned n;                    /* --gx-frameskip N: only every (N+1)th frame is drawn (state still decoded) */
    if (gx_citro_opt_frameskip && !wii_gx_must_draw && n++ % (gx_citro_opt_frameskip + 1u)) { C.st.frames_frameskip++; C.last_skipped = 1; return 0; }
    if (!gpu_begin()) { C.st.frames_skipped++; C.last_skipped = 1; C.row++; return 0; }
    C.in_frame = 1; C.row = 0;
    if (C.st.frames_drawn % 256 == 0) C.st.linear_free = linearSpaceFree();
    if (g_gxp_want && S.on) { g_gxp_want = 0; if (!g_gxp.on) { gxp_start(&g_gxp); printf("3DS: measuring the GPU in this scene (some seconds, it flickers)\n"); } }
    g_gxp_now = gxp_next(&g_gxp);
    if (gxp_done(&g_gxp)) gxp_report();
    const int lev = g_gxp.on ? C.res_now : gx_citro_opt_efbfull || gx_citro_opt_res == 512 ? 1 : gx_citro_opt_res ? 0 : g_res.level;
    if (lev != C.res_now) {               /* another number of pixels: what the EFB holds has the wrong size, all of it is made anew */
        C.res_now = lev; C.last_skipped = 1; wii_gx_efb_anew = 1;
    }
    wii_gx_efb_row = C.res_now && gx_citro_opt_copysmall ? 640 : 1024;       /* full-screen copies with as many texels as the EFB has */
    if (g_probe_req) probe_run();         /* the GPU finished the last frame: its targets can be read */
    stream_begin();
    /* the GPU finished every frame but at most the last one: what was let go before that began can be deleted */
    if (gx_citro_opt_direct_check) g_chk_at = cmd_ptr();
    flush_free(&C.free_later);
    C.free_later = C.free_now; C.free_now = NULL;
    wii_gx_batch_begin(&C.batch);         /* VBO + index buffer empty, attribute base = VBO start */
    C.state_valid = 0;
    efb_matrix();
    draw_on_efb();
    C.xf_mode = 1; pass_mode();           /* the last frame may have ended in xf mode */
    if (C.last_skipped) {                 /* the skipped frame's end-of-frame clear never ran */
        stream_split();                   /* (empty) C3D_RenderTargetClear hands over what is there without the write-back */
        C3D_RenderTargetClear(C.efb, C3D_CLEAR_ALL, rgba32(C.clear_rgba), gx_zmap_raw24(C.clear_z, zmode()));
        C.last_skipped = 0;
    }
    C.st.frames_drawn++;
    return 1;
}

static C3D_Tex* unit_tex(const WiiPicaState* s, int u);
static void apply_state(const WiiPicaState* s)
{
    if (C.state_valid && !memcmp(&C.applied, s, sizeof *s)) return;
    for (int i = 0; i < 6; i++) {
        C3D_TexEnv* e = C3D_GetTexEnv(i);
        C3D_TexEnvInit(e);                /* REPLACE PREVIOUS: stages past nstages pass through */
        if (i >= s->nstages) continue;
        const WiiPicaStage* p = &s->st[i];
        C3D_TexEnvSrc(e, C3D_RGB, p->src_rgb[0], p->src_rgb[1], p->src_rgb[2]);
        C3D_TexEnvSrc(e, C3D_Alpha, p->src_a[0], p->src_a[1], p->src_a[2]);
        C3D_TexEnvOpRgb(e, p->op_rgb[0], p->op_rgb[1], p->op_rgb[2]);
        C3D_TexEnvOpAlpha(e, p->op_a[0], p->op_a[1], p->op_a[2]);
        C3D_TexEnvFunc(e, C3D_RGB, p->func_rgb);
        C3D_TexEnvFunc(e, C3D_Alpha, p->func_a);
        C3D_TexEnvScale(e, C3D_RGB, p->scale_rgb);
        C3D_TexEnvScale(e, C3D_Alpha, p->scale_a);
        C3D_TexEnvColor(e, rgba32(p->konst));
    }
    C3D_TexEnvBufUpdate(C3D_RGB, s->buf_upd_rgb);
    C3D_TexEnvBufUpdate(C3D_Alpha, s->buf_upd_a);
    C3D_TexEnvBufColor(rgba32(s->buf_color));
    for (int u = 0; u < 3; u++) C3D_TexBind(u, unit_tex(s, u));
    if (s->blend_on) C3D_AlphaBlend(s->blend_eq, s->blend_eq, s->blend_src, s->blend_dst, s->blend_src, s->blend_dst);
    else C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_AlphaTest(s->atest_on, s->atest_func, s->atest_ref);
    uint32_t box[4];
    gx_scissor_box(s->sc_x0, s->sc_y0, s->sc_x1, s->sc_y1, efb_pix_w(), efb_pix_h(), EFB_FLIP_T, box);
    C3D_SetScissor(GPU_SCISSOR_NORMAL, box[0], box[1], box[2], box[3]);
    const int mask = (s->write_rgb ? GPU_WRITE_RED | GPU_WRITE_GREEN | GPU_WRITE_BLUE : 0) | (s->write_a ? GPU_WRITE_ALPHA : 0) |
                     (s->zwrite ? GPU_WRITE_DEPTH : 0);
    /* the PICA writes depth only with the test on: GX z-update without z-compare = test ALWAYS */
    C3D_DepthTest(s->ztest_on || s->zwrite, s->ztest_on ? (GPU_TESTFUNC)gx_zfunc(s->zfunc, zmode()) : GPU_ALWAYS, mask);
    C3D_CullFace((GPU_CULLMODE)gx_cull_reg(s->cull, EFB_FLIP_T));
    C.applied = *s;
    C.state_valid = 1;
}

/* Every C3D call other than a draw must come after this: the pending draws use the state applied now. */
static void flush_pending(void) { wii_gx_batch_flush(&C.batch); }

/* wii_gx_batch callbacks */
static void op_set_base(void* u, const WiiPicaVtx* base)
{
    (void)u;
    C3D_BufInfo* bi = C3D_GetBufInfo();   /* marks the buffer config dirty: sent with the next draw */
    if (!bi) return;
    BufInfo_Init(bi);
    BufInfo_Add(bi, base, sizeof(WiiPicaVtx), 5, 0x43210);
}
static void op_apply(void* u, const WiiPicaState* s) { (void)u; apply_state(s); }
static void op_draw_elements(void* u, const uint16_t* idx, unsigned n)
{
    (void)u;
    C3D_DrawElements(GPU_TRIANGLES, (int)n, C3D_UNSIGNED_SHORT, idx);
    C.st.gpu_draws++;
    C.f_gpu++;
    S.draws++;
}
static void op_draw_quad(void* u, unsigned first) { (void)u; C3D_DrawArrays(GPU_TRIANGLE_STRIP, (int)first, 4); }
static const WiiGxBatchOps g_batch_ops = { op_set_base, op_apply, op_draw_elements, op_draw_quad };

/* ---- draws written without citro3d (gx_direct.h). On from the first xf draw citro3d made (everything of its context is on
 * the GPU then) until any other work: pass_mode() -> direct_leave() hands the uniforms back and has all state set again. */
static GxDirect g_dir;
static int g_direct;
static uint32_t g_pend[3];                /* GX matrix rows (bits) changed and not yet handed to citro3d (g_direct: g_dir.pend) */
static u32 g_lin_phys;                    /* physical - virtual address of the linear heap */
static GxdRegs *g_chk_gpu, *g_chk_c3d;    /* --gx-direct-check: the GPU's registers / what they would be with citro3d alone */
static u32* g_chk_buf;
#define CHK_WORDS 8192u
static void chk_sync(void)                /* what citro3d wrote since the last look: into both */
{
    u32* const now = cmd_ptr();
    if (g_chk_at && now > g_chk_at) { gxd_parse(g_chk_gpu, (const uint32_t*)g_chk_at, (const uint32_t*)now, NULL, NULL); gxd_parse(g_chk_c3d, (const uint32_t*)g_chk_at, (const uint32_t*)now, NULL, NULL); }
    g_chk_at = now;
}
static void chk_compare(void)
{
    unsigned bad = 0;
    for (unsigned r = 0; r < 0x400; r++)
        if (g_chk_gpu->reg[r] != g_chk_c3d->reg[r]) { if (C.st.direct_bad + bad++ < 24) printf("gx direct: draw %llu: register 0x%03X is %08lX, citro3d has %08lX\n", (unsigned long long)C.st.direct_checked, r, (unsigned long)g_chk_gpu->reg[r], (unsigned long)g_chk_c3d->reg[r]); }
    for (unsigned r = 0; r < 96; r++) {
        const unsigned row = r - (unsigned)C.loc.xfm;          /* a matrix row still to be sent: not read by the short path */
        if (row < WII_GX_XF_ROWS && (g_direct ? g_dir.pend : g_pend)[row >> 5] >> (row & 31) & 1) continue;      /* (frame end: direct_leave was there) */
        int same = 1;                     /* citro_xf_draw compares floats: a 0 on the GPU stays where -0 is asked for */
        for (int k = 0; k < 4; k++) { float a, b; memcpy(&a, &g_chk_gpu->unif[r][k], 4); memcpy(&b, &g_chk_c3d->unif[r][k], 4); same &= g_chk_gpu->unif[r][k] == g_chk_c3d->unif[r][k] || a == b; }
        if (!same) { if (C.st.direct_bad + bad++ < 24) printf("gx direct: draw %llu: uniform c%u differs\n", (unsigned long long)C.st.direct_checked, r); }
    }
    for (unsigned k = 0; k < 16; k++)
        if (memcmp(g_chk_gpu->fix[k], g_chk_c3d->fix[k], 12)) { if (C.st.direct_bad + bad++ < 24) printf("gx direct: draw %llu: fixed attribute %u differs\n", (unsigned long long)C.st.direct_checked, k); }
    C.st.direct_checked++;
    if (bad) { C.st.direct_bad++; *g_chk_gpu = *g_chk_c3d; }
}
static void direct_leave(void)
{
    if (!g_direct) return;
    g_direct = 0;
    for (int r = 0; r < 96; r++) { C3D_FVec* p = &C3D_FVUnif[GPU_VERTEX_SHADER][r]; const float* u = g_dir.u[r]; p->x = u[0]; p->y = u[1]; p->z = u[2]; p->w = u[3]; }
    C3D_BoolUnifs[GPU_VERTEX_SHADER] = (u16)g_dir.bools;
    for (int i = 0; i < 3; i++) g_pend[i] |= g_dir.pend[i];
    C.state_valid = 0; C.xf_attr_valid = 0;
}
static void direct_enter(void)            /* citro3d has just made an xf draw */
{
    for (int r = 0; r < 96; r++) { const C3D_FVec* p = &C3D_FVUnif[GPU_VERTEX_SHADER][r]; float* u = g_dir.u[r]; u[0] = p->x; u[1] = p->y; u[2] = p->z; u[3] = p->w; }
    g_dir.bools = C3D_BoolUnifs[GPU_VERTEX_SHADER];
    g_dir.zmode = zmode();
    g_dir.pix_w = efb_pix_w(); g_dir.pix_h = efb_pix_h(); g_dir.flip = EFB_FLIP_T;
    gxd_reset(&g_dir);
    memset(g_dir.pend, 0, sizeof g_dir.pend); g_dir.over = 0;     /* citro_xf_draw took the rows; blk[] is made anew */
    g_direct = 1;
}
static void direct_tex(GxdTex* o, C3D_Tex* t)
{
    o->r[0] = t->border; o->r[1] = t->dim; o->r[2] = t->param; o->r[3] = t->lodParam; o->r[4] = osConvertVirtToPhys(t->data) >> 3;
    o->type = (u32)t->fmt & 15u;
}
static C3D_Tex* unit_tex(const WiiPicaState* s, int u)   /* unit u's texture with its filter and wrap set (apply_state too) */
{
    CTex* t = u < s->ntex && s->tex[u].tex ? (CTex*)s->tex[u].tex->handle : NULL;
    if (!t || !t->tex.data) return t && t->copy_lost ? &C.nothing : &C.dummy;   /* no storage */
    C3D_TexSetFilter(&t->tex, s->tex[u].linear ? GPU_LINEAR : GPU_NEAREST, s->tex[u].linear ? GPU_LINEAR : GPU_NEAREST);
    C3D_TexSetWrap(&t->tex, s->tex[u].wrap_s, s->tex[u].wrap_t);
    /* smaller levels: most of the scene's textures are read at 2 to 8 texels a pixel (dumps of level 1-1 and the world map), each
       from another place in slow memory */
    t->tex.maxLevel = s->tex[u].small ? (u8)t->levels : 0;
    t->tex.lodBias = MIP_BIAS & 0x1FFF;
    return &t->tex;
}
/* view space -> the EFB target's clip space: the EFB matrix * x's viewport and projection (in double, as wii_gx_xf_uniforms) */
static const float (*xf_clip(const WiiGxXf* x))[4]
{
    static float vc[4][4], ep[4][4], clip[4][4];
    static int have;
    if (!have || !wii_words_same(vc, x->view_clip, 16) || !wii_words_same(ep, C.efb_proj, 16)) {
        have = 1;
        memcpy(vc, x->view_clip, sizeof vc); memcpy(ep, C.efb_proj, sizeof ep);
        for (int r = 0; r < 4; r++)
            for (int k = 0; k < 4; k++) {
                double v = 0;
                for (int j = 0; j < 4; j++) v += (double)ep[r][j] * vc[j][k];
                clip[r][k] = (float)v;
            }
    }
    return (const float (*)[4])clip;
}
static void direct_draw(const WiiPicaState* s, const WiiGxXf* x, const WiiXfFold* fold, const WiiXfLayout* lay, const uint16_t* idx, const WiiXfPiece* pc, unsigned np)
{
    GxdTex tex[WII_PICA_TEXUNITS];
    const int same = gxd_same_state(&g_dir, s);
    if (!same) for (int u = 0; u < WII_PICA_TEXUNITS; u++) direct_tex(&tex[u], unit_tex(s, u));
    uint32_t off[WII_GX_XF_INPUTS];
    for (int b = 0; b < lay->nbuf; b++) off[b] = (u32)lay->buf[b].p + g_lin_phys - 0x18000000u;   /* BufInfo_Init's base */
    u32 *cb, n, o;
    GPUCMD_GetBuffer(&cb, &n, &o);
    uint32_t* const c0 = (uint32_t*)(cb + o);
    const uint32_t ib = (u32)idx + g_lin_phys - 0x18000000u;
    uint32_t* c1 = gxd_draw(&g_dir, c0, same ? NULL : s, same ? NULL : tex, x, &C.loc, xf_clip(x), fold, lay, off, ib + 2 * pc[0].first, pc[0].n);
    for (unsigned i = 1; i < np; i++) c1 = gxd_again(&g_dir, c1, ib + 2 * pc[i].first, pc[i].n);
    GPUCMD_SetBufferOffset(o + (u32)(c1 - c0));
    /* citro3d's "something was drawn": without it neither the end of a list nor a change of the render target writes the GPU's
       frame buffer cache to memory, and an EFB copy after a list was handed over reads old pixels (not in Azahar) */
    if (S.ok) CTX_FLAGS |= 2u;
}

static inline void fvec_set(C3D_FVec* p, const float v[4]) { p->x = v[0]; p->y = v[1]; p->z = v[2]; p->w = v[3]; }

/* Back to pass mode (CPU-transformed draws, quads): WiiPicaVtx attributes from the batch's base, b_xf off, proj = the
 * EFB matrix (the quads set their own after this). Call before any wii_gx_batch draw / quad. */
static void pass_mode(void)
{
    if (!C.xf_mode) return;
    C.xf_mode = 0;
    direct_leave();
    C3D_SetAttrInfo(&C.ai_pass);
    C.xf_attr_valid = 0;
    op_set_base(NULL, C.batch.vbo + C.batch.base);
    if (C.xf_ok) {
        C3D_BoolUnifs[GPU_VERTEX_SHADER] &= (u16)~(1u << C.loc.b_xf | (C.loc.b_fast >= 0 ? 1u << C.loc.b_fast : 0u));
        C3D_BoolUnifsDirty[GPU_VERTEX_SHADER] = true;
    }
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, C.loc.proj, &C.efb_mtx);
}

/* wii_gx.h xf_alloc: a raw room of the VBO / index buffer (sends the pending batched draws first: draw order) */
static uint8_t* be_xf_alloc(void* u, unsigned bytes, unsigned nidx, uint16_t** idx)
{
    (void)u;
    if (!C.in_frame || cmdbuf_low()) return NULL;
    uint8_t* p = wii_gx_batch_raw(&C.batch, bytes, nidx, idx);
    if (!p) C.f_dropped++;
    return p;
}

/* wii_gx.h vc_pool: the vertex cache. The GPU reads it, so linear memory; both frame ends write it back (frame_end) */
#define VC_POOL_BYTES (6u << 20)          /* host dumps: d150 2.5 MB, zb150 5.4 MB for a whole run */
static uint8_t* be_vc_pool(void* u, size_t* bytes)
{
    (void)u;
    if (!g_vc_pool) g_vc_pool = linearAlloc(VC_POOL_BYTES);
    *bytes = g_vc_pool ? VC_POOL_BYTES : 0;
    return g_vc_pool;
}

static void pend_rows(const WiiGxXf* x)   /* a run that is not drawn: its GX matrix rows are sent with a later one */
{
    uint32_t* const p = g_direct ? g_dir.pend : g_pend;
    for (int i = 0; i < 3; i++) p[i] |= x->rows_dirty[i];
    if (gx_citro_opt_direct_check && g_direct) for (int i = 0; i < 3; i++) g_pend[i] |= x->rows_dirty[i];   /* the reference's too */
}
static void take_rows(const WiiGxXf* x)   /* the GX matrix rows written since the last xf draw, to citro3d */
{
    for (int r = 0; r < WII_GX_XF_ROWS; r++)
        if (((x->rows_dirty[r >> 5] | g_pend[r >> 5]) >> (r & 31)) & 1) fvec_set(C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, C.loc.xfm + r, 1), x->xfm + 4 * r);
    memset(g_pend, 0, sizeof g_pend);
}
/* an xf draw through citro3d (the first after any other work; all of them with --gx-no-direct). fold: wii_xf_fold's
 * result for a short path of the shader, NULL: the general one */
static void citro_xf_draw(const WiiPicaState* s, const WiiGxXf* x, const WiiXfFold* fold, const WiiXfLayout* lay, const uint16_t* idx, const WiiXfPiece* pc, unsigned np)
{
    take_rows(x);
    apply_state(s);
    /* the other uniforms: only those that changed (C3D_FVUnif is what was sent) */
    static float c[96][4];
    uint16_t b = C3D_BoolUnifs[GPU_VERTEX_SHADER];
    if (fold) { b = wii_xf_fold_bools(fold, &C.loc, b); memcpy(c[C.loc.proj], fold->c, fold->n * sizeof c[0]); }
    else wii_gx_xf_uniforms(x, &C.loc, (const float (*)[4])C.efb_proj, c, &b);
    for (int k = 0; k < (fold ? (int)fold->n : C.nblock); k++) {
        const int r = fold ? C.loc.proj + k : C.block[k];
        const C3D_FVec* p = &C3D_FVUnif[GPU_VERTEX_SHADER][r];
        if (p->x != c[r][0] || p->y != c[r][1] || p->z != c[r][2] || p->w != c[r][3]) fvec_set(C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, r, 1), c[r]);
    }
    if (b != C3D_BoolUnifs[GPU_VERTEX_SHADER]) { C3D_BoolUnifs[GPU_VERTEX_SHADER] = b; C3D_BoolUnifsDirty[GPU_VERTEX_SHADER] = true; }
    uint64_t key = 0;
    for (int k = 0; k < lay->nattr; k++) key |= (uint64_t)(lay->reg[k] << 6 | lay->fmt[k] << 3 | lay->cnt[k]) << (9 * k);
    if (!C.xf_attr_valid || key != C.xf_attr_key) {
        C3D_AttrInfo* ai = C3D_GetAttrInfo();
        AttrInfo_Init(ai);
        for (int k = 0; k < lay->nattr; k++) {
            if (lay->cnt[k]) AttrInfo_AddLoader(ai, lay->reg[k], (GPU_FORMATS)lay->fmt[k], lay->cnt[k]);
            else AttrInfo_AddFixed(ai, lay->reg[k]);
        }
        C.xf_attr_key = key; C.xf_attr_valid = 1;
    }
    C3D_BufInfo* bi = C3D_GetBufInfo();
    BufInfo_Init(bi);
    for (int b = 0; b < lay->nbuf; b++) {
        u64 perm = 0;
        for (unsigned j = 0; j < lay->buf[b].n; j++) perm |= (u64)lay->buf[b].attr[j] << (4 * j);
        BufInfo_Add(bi, lay->buf[b].p, (ptrdiff_t)lay->buf[b].stride, (int)lay->buf[b].n, perm);
    }
    for (int k = 0; k < lay->nattr; k++) {          /* L0: fixed attributes, sent before every draw (not cached: the
                                                      hardware may not keep them, hardware run 6) */
        if (lay->cnt[k]) continue;
        C3D_FVec* f = C3D_FixedAttribGetWritePtr(k);
        if (f) fvec_set(f, lay->fixed[k]);
    }
    for (unsigned i = 0; i < np; i++) C3D_DrawElements(GPU_TRIANGLES, (int)pc[i].n, C3D_UNSIGNED_SHORT, idx + pc[i].first);
}

/* wii_gx.h xf_draw: one run of GX draws transformed by gx_xf.v.pica */
static void be_xf_draw(void* u, const WiiPicaState* s, const WiiGxXf* x, const uint8_t* data, unsigned nv, const uint16_t* idx, unsigned ni)
{
    (void)u;
    flush_pending();                              /* a run of the vertex cache comes without an xf_alloc before it */
    if (!C.in_frame || !nv || !ni || s->sc_x0 >= s->sc_x1 || s->sc_y0 >= s->sc_y1 || cmdbuf_low()) { pend_rows(x); return; }
    /* the shader's short path (hardware run 8: the vertices were more than half of the GPU's time on the world map) */
    static WiiXfFold fv;
    const int kind = gx_citro_opt_fold && C.loc.b_fast >= 0 ? wii_xf_fold(x, xf_clip(x), &fv) : WII_XF_GENERAL;
    const WiiXfFold* const fold = kind != WII_XF_GENERAL ? &fv : NULL;
    WiiXfPiece pc[WII_XF_PIECES] = {{0, ni}};
    unsigned np = 1, seen = ni;
    if (fold && kind != WII_XF_SKIN && x->has_box && gx_citro_opt_cull) {
        if (x->nchunk && gx_citro_opt_chunks) {   /* only the parts of it that can be seen (wii_xf_chunk.h) */
            float win[4];
            wii_xf_window(s, EFB_FLIP_T, win);
            np = wii_xf_chunks_visible(x->chunk, ni, x->box, (const float (*)[4])fv.c, win, !s->cull || !EFB_FLIP_T ? s->cull : 3u - s->cull, pc);
            seen = 0;
            for (unsigned i = 0; i < np; i++) seen += pc[i].n;
        } else np = !wii_xf_box_outside((const float (*)[4])fv.c, x->box);
        if (!np) {
            pend_rows(x);
            C.st.culled_draws++; C.st.culled_verts += nv;
            return;
        }
    }
    static WiiPicaState ps;
    const unsigned probe = g_gxp_now & 15u;
    if (__builtin_expect(probe, 0)) {             /* gx_probe.h: a part of the work is left out */
        if (probe == GXP_NO_DRAWS || (probe == GXP_NO_MODELS && (kind == WII_XF_NORMAL || kind == WII_XF_SKIN))) { pend_rows(x); return; }
        if (probe == GXP_ONE_TRIANGLE) { np = 1; pc[0].n = seen = 3; }
        if (probe == GXP_NO_PIXELS) { ps = *s; ps.sc_x0 = ps.sc_y0 = 0; ps.sc_x1 = ps.sc_y1 = 2; s = &ps; }
        if (probe == GXP_TINY_TEX) { ps = *s; for (int u = 0; u < ps.ntex; u++) ps.tex[u].tex = NULL; s = &ps; }
    }
    const unsigned nseen = seen == ni ? nv : (unsigned)((uint64_t)nv * seen / ni);       /* vertices, about */
    C.st.kind_draws[kind]++; C.st.kind_verts[kind] += nseen;
    C.st.culled_verts += nv - nseen; C.st.pieces += np;
    /* inputs: layout gx_citro_opt_layout (wii_xf_layout.h; hardware run 6: the 2DS drew no textured xf draw with
       L0, main.c tests them at start-up: gx_variant.h); L2, L3 write their data into a raw room of the VBO */
    const int L = !fold && gx_citro_opt_layout >= 0 && gx_citro_opt_layout < WII_XF_LAYOUTS ? gx_citro_opt_layout : 0;
    uint8_t* out = NULL;
    const unsigned extra = wii_xf_layout_bytes(x, nv, L);
    if (extra) {
        uint16_t* none;
        out = wii_gx_batch_raw(&C.batch, extra, 0, &none);
        if (!out) { C.st.vbo_full++; C.f_dropped++; pend_rows(x); return; }
    }
    WiiXfLayout lay;
    if (fold) wii_xf_layout_fold(x, data, kind, fv.norm, &lay);
    else wii_xf_layout_build(x, data, nv, L, out, &lay);
    if (!L && lay.bad) {                          /* two units read the same normals, and not by a short path: the inputs copied together */
        uint16_t* none;
        out = wii_gx_batch_raw(&C.batch, wii_xf_layout_bytes(x, nv, 3), 0, &none);
        if (!out) { C.st.vbo_full++; C.f_dropped++; pend_rows(x); return; }
        wii_xf_layout_build(x, data, nv, 3, out, &lay);
        C.st.relaid++;
    }
    if (!gx_citro_opt_direct) direct_leave();     /* main.c's start-up test switches it while the game runs */
    C.xf_mode = 1;
    if (gx_citro_opt_direct_check && !g_chk_buf) {
        g_chk_buf = malloc(CHK_WORDS * 4); g_chk_gpu = calloc(1, sizeof *g_chk_gpu); g_chk_c3d = calloc(1, sizeof *g_chk_c3d);
        if (!g_chk_buf || !g_chk_gpu || !g_chk_c3d) { gx_citro_opt_direct_check = 0; printf("gx direct: no memory for the check\n"); }
        g_chk_at = cmd_ptr();
    }
    if (g_direct && gx_citro_opt_direct_check) {  /* what citro3d would write, into a buffer of its own */
        u32 *cb, cn, co;
        chk_sync();
        GPUCMD_GetBuffer(&cb, &cn, &co);
        GPUCMD_SetBuffer(g_chk_buf, CHK_WORDS, 0);
        citro_xf_draw(s, x, fold, &lay, idx, pc, np);
        gxd_parse(g_chk_c3d, (const uint32_t*)g_chk_buf, (const uint32_t*)cmd_ptr(), NULL, NULL);
        GPUCMD_SetBuffer(cb, cn, co);
        direct_draw(s, x, fold, &lay, idx, pc, np);
        gxd_parse(g_chk_gpu, (const uint32_t*)g_chk_at, (const uint32_t*)cmd_ptr(), NULL, NULL);
        g_chk_at = cmd_ptr();
        chk_compare();
    } else if (g_direct) { direct_draw(s, x, fold, &lay, idx, pc, np); C.st.direct_draws++; }
    else {
        citro_xf_draw(s, x, fold, &lay, idx, pc, np);
        if (gx_citro_opt_direct) direct_enter();
    }
    if (gx_citro_opt_use_check && S.on) {
        for (int b = 0; b < lay.nbuf; b++) use_note("vertices", lay.buf[b].p, lay.buf[b].stride * nv);
        use_note("indices", idx, ni * 2);
        for (int k = 0; k < s->ntex; k++) if (s->tex[k].tex && s->tex[k].tex->data) use_note("texture", s->tex[k].tex->data, (u32)wii_gx_pica_bytes(s->tex[k].tex->fmt, s->tex[k].tex->w, s->tex[k].tex->h));
    }
    C.st.gpu_draws++; C.st.xf_draws++; C.st.draws++;
    C.f_gpu++; C.f_xf++; C.f_draws++;
    stream_draw();
}

/* GX draws in a row with an identical state become one GPU draw (wii_gx_batch.c).
 * World map (host dump d150): 56 GX draws per run of identical state, 10950 GX draws a frame -> ~195 GPU draws. */
static void be_draw(void* u, const WiiPicaState* s, const WiiPicaVtx* v, unsigned nv, const uint16_t* idx, unsigned ni)
{
    (void)u;
    if (!C.in_frame || nv == 0 || s->sc_x0 >= s->sc_x1 || s->sc_y0 >= s->sc_y1 || cmdbuf_low()) return;
    pass_mode();
    if (!wii_gx_batch_draw(&C.batch, s, v, nv, idx, ni, gx_citro_opt_merge)) { C.f_dropped++; return; }
    C.st.draws++;
    C.f_draws++;
}

/* GX clear of the copy rectangle (cx cy cw ch: the part of it that needs it): constant color, depth = the clear value, GX write masks, no test */
static void clear_rect(const WiiGxCopy* c)
{
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, C.loc.proj, &C.ident);
    simple_env(0, rgba32(c->clear_rgba));
    C3D_TexBind(0, &C.dummy);
    const int mask = (c->clear_rgb ? GPU_WRITE_RED | GPU_WRITE_GREEN | GPU_WRITE_BLUE : 0) | (c->clear_a ? GPU_WRITE_ALPHA : 0) |
                     (c->clear_z ? GPU_WRITE_DEPTH : 0);
    C3D_DepthTest(true, GPU_ALWAYS, mask);
    const float z = gx_zmap(-(float)c->clear_zval / 16777215.0f, zmode());   /* as the draws (gx_zrange.h) */
    quad(efb_ndc_x((float)c->cx), efb_ndc_y((float)c->cy), efb_ndc_x((float)(c->cx + c->cw)), efb_ndc_y((float)(c->cy + c->ch)), z, 0, 0, 0, 0);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, C.loc.proj, &C.efb_mtx);
}

/* ---- texels of a small EFB copy for the CPU (wii_gx.h want_px). The CPU cannot read VRAM: the GPU copies them to linear memory behind
 * the list that made the copy; they are there when the frame is finished. */
#define PX_BYTES (64u * 64u * 4u)         /* the largest copy given back */
#define PX_REQS 24u                       /* that many at a time */
#define PX_EVERY 8u                       /* one that changes all the time (coins, water): every that many pictures */
static struct { CTex* t; u32 pic, bytes, tile; } g_px[PX_REQS];
static u8* g_px_mem;
static void px_ask(CTex* t, WiiGxTex* gt)
{
    unsigned i = 0;
    const u32 bytes = (u32)t->tex.width * t->tex.height * 4u;
    gt->px_late = 1;
    if (!S.on || bytes > PX_BYTES || t->tex.width != gt->w || t->tex.height != gt->h) { C.st.px_late++; return; }
    const int each = gt->want_px > 1;     /* every picture of it is wanted, each under its own name (wii_gx_tiles.h) */
    if (!each && t->px && S.f.sent - t->px_pic < PX_EVERY) return;       /* (px_late: the copy is made again until it could be read) */
    if (!g_px_mem && !(g_px_mem = linearAlloc(PX_REQS * PX_BYTES))) { C.st.px_late++; return; }
    if (!each) for (unsigned k = 0; k < PX_REQS; k++) if (g_px[k].t == t) g_px[k].t = NULL;       /* an older content of it */
    while (i < PX_REQS && (g_px[i].t || (g_px[i].bytes && (int32_t)(S.f.shown - g_px[i].pic) <= 0))) i++;
    if (i == PX_REQS) { C.st.px_late++; return; }
    stream_split();                       /* the copy itself first */
    if (queue_idle()) S.run = (u32)svcGetSystemTick();
    GX_TextureCopy((u32*)t->tex.data, GX_BUFFER_DIM((bytes >> 4), 0), (u32*)(void*)(g_px_mem + i * PX_BYTES), GX_BUFFER_DIM((bytes >> 4), 0), bytes, BIT(3));
    g_px[i].t = t; g_px[i].pic = S.f.sent; g_px[i].bytes = bytes; g_px[i].tile = each ? gt->px_tile_next : 0;
    t->gt = gt; t->px_pic = S.f.sent;
    gt->px_late = 0;
    C.st.px_reads++;
}
static void px_take(void)                 /* a frame begins: those of finished frames */
{
    for (unsigned i = 0; i < PX_REQS; i++) {
        CTex* const t = g_px[i].t;
        if (!g_px[i].bytes || (int32_t)(S.f.shown - g_px[i].pic) <= 0) continue;
        const u32 bytes = g_px[i].bytes;
        g_px[i].t = NULL; g_px[i].bytes = 0;
        if (!t) continue;
        const u8* const from = g_px_mem + i * PX_BYTES;
        GSPGPU_InvalidateDataCache(from, bytes);
        if (!t->px && !(t->px = malloc(bytes))) continue;
        memcpy(t->px, from, bytes);
        t->gt->px = t->px; t->gt->px_gen++; t->gt->px_tile = g_px[i].tile;
    }
}
static void px_forget(const CTex* t) { for (unsigned i = 0; i < PX_REQS; i++) if (g_px[i].t == t) g_px[i].t = NULL; }

/* EFB -> the copy's texture, on the GPU */
static void copy_to_tex(const WiiGxCopy* c)
{
    WiiGxTex* gt = c->tex;
    CTex* t = (CTex*)gt->handle;
    gt->lost = 1;
    if (!t->rt) {                         /* first copy into it: becomes a VRAM render target */
        unsigned rw, rh;                  /* its real size: at most 512x256 (gx_copysize.h) */
        gx_copy_dims(gt->w, gt->h, gx_citro_opt_copysmall, &rw, &rh);
        CTex** pp = &C.rt_pool;
        while (*pp && ((*pp)->tex.width != rw || (*pp)->tex.height != rh)) pp = &(*pp)->next_free;
        if (t->tex.data) {                /* the linear texture: freed later (draws of this frame may use it) */
            CTex* old = calloc(1, sizeof *old);
            if (!old) { C.st.copy_failed++; return; }
            old->tex = t->tex;
            old->next_free = C.free_now; C.free_now = old;
            memset(&t->tex, 0, sizeof t->tex);
        }
        gt->data = NULL;                  /* GPU only from now on: wii_gx.c must not write or bake it */
        if (*pp) {                        /* same size in the pool: take its texture + target */
            CTex* p = *pp; *pp = p->next_free;
            t->tex = p->tex; t->rt = p->rt;
            free(p->px);
            free(p);
            C.st.rt_reused++;
        } else {
            t->copy_lost = 1;
            C.state_valid = 0;            /* the draws after this bind C.nothing */
            if (!C3D_TexInitVRAM(&t->tex, (u16)rw, (u16)rh, GPU_RGBA8)) { memset(&t->tex, 0, sizeof t->tex); C.st.copy_failed++; C.trim_pool |= trim_worth(); wii_gx_copy_no_room = 1; return; }
            t->rt = C3D_RenderTargetCreateFromTex(&t->tex, GPU_TEXFACE_2D, 0, -1);
            if (!t->rt) { C3D_TexDelete(&t->tex); memset(&t->tex, 0, sizeof t->tex); C.st.copy_failed++; return; }
            C.st.rt_created++;
        }
        t->copy_lost = 0;
    }
    const int st = c->half ? 2 : 1;
    /* the part that changes (px py pw ph), a little more for the filter; the image in [0, iw/w] x [0, ih/h] of the texture */
    int x0 = c->px - 4, y0 = c->py - 4, x1 = c->px + c->pw + 4, y1 = c->py + c->ph + 4;
    if (x0 < c->x) x0 = c->x;
    if (y0 < c->y) y0 = c->y;
    if (x1 > c->x + (int)gt->iw * st || c->pw >= c->w) x1 = c->x + (int)gt->iw * st;
    if (y1 > c->y + (int)gt->ih * st || c->ph >= c->h) y1 = c->y + (int)gt->ih * st;
    /* destination: GX row 0 at t = 0 (NDC y -1) */
    const float kx = 2.0f / (float)(st * (int)gt->w), ky = 2.0f / (float)(st * (int)gt->h);
    const float dx0 = (float)(x0 - c->x) * kx - 1.0f, dy0 = (float)(y0 - c->y) * ky - 1.0f, dx1 = (float)(x1 - c->x) * kx - 1.0f, dy1 = (float)(y1 - c->y) * ky - 1.0f;
    C3D_FrameDrawOn(t->rt);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, C.loc.proj, &C.ident);
    simple_env(1, 0);
    if (c->fmt == 7) C3D_TexEnvOpRgb(C3D_GetTexEnv(0), GPU_TEVOP_RGB_SRC_ALPHA, GPU_TEVOP_RGB_SRC_ALPHA, GPU_TEVOP_RGB_SRC_ALPHA);     /* GX_CTF_A8: read as r = g = b = a */
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    /* z -0.5: inside the clip volume (z = 0 is dropped on hardware, gx_zrange.h); the copy target has no depth */
    if (COPY_FLIP_T) efb_quad(dx0, -dy0, dx1, -dy1, -0.5f, (float)x0, (float)y0, (float)x1, (float)y1);
    else efb_quad(dx0, dy0, dx1, dy1, -0.5f, (float)x0, (float)y0, (float)x1, (float)y1);
    gt->lost = 0;
    if (gt->want_px) px_ask(t, gt);
    draw_on_efb();
    C.st.efb_copies++;
    C.f_copies++;
}

/* the finished frame: EFB rectangle -> top screen, 4:3 centered */
static void present(const WiiGxCopy* c)
{
    static unsigned n;
    if (C.top_w != c->w || C.top_h != c->h || !(n++ & 63)) {        /* its borders stay black: nothing draws there (now and then: HOME menu) */
        C.top_w = c->w; C.top_h = c->h;
        stream_split();                   /* C3D_RenderTargetClear hands the list over without the write-back */
        C3D_RenderTargetClear(C.top, C3D_CLEAR_COLOR, 0x000000FF, 0);   /* no depth buffer: colour only */
    }
    C3D_FrameDrawOn(C.top);
    C3D_Mtx m;
    Mtx_OrthoTilt(&m, -1.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f, true);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, C.loc.proj, &m);
    simple_env(1, 0);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    const float hw = 320.0f / 400, hh = (320.0f * c->h / c->w) / SCREEN_H;   /* 320 of the screen's 400 columns (640 of 800), GX aspect */
    efb_quad(-hw, hh, hw, -hh, 0.0f, (float)c->x, (float)c->y, (float)(c->x + c->w), (float)(c->y + c->h));
}

/* Frame end (hardware run 6, 2026-12-14: L2 cache / 804 MHz on the 2DS made the game slower). C3D_FrameEnd(0) cleans the
 * WHOLE linear heap (40.9 MB) out of the CPU caches every frame (GSPGPU_FlushDataCache(__ctru_linear_heap, size) in
 * citro3d renderqueue.o, disassembled) = ~1.3 M cache lines, with the New 3DS L2 cache also through the L2 controller.
 * The GPU reads from linear memory only: the command list (GX_CMDLIST_FLUSH makes GSP flush exactly it), this frame's
 * VBO + index buffer ranges (flushed here: wii_gx_batch vbo_used / ibo_used only grow within a frame), textures
 * (C3D_TexFlush right after the CPU wrote them: be_tex_upload, --gx-nocopy fill, the dummy). VRAM (EFB, copy targets,
 * top target) is GPU-only. --gx-full-flush: the old way (A/B). */
static void frame_end(void)
{
    if (gx_citro_opt_direct_check && g_chk_buf) { chk_sync(); chk_compare(); }   /* also after everything citro3d did in between */
    const u64 t0 = svcGetSystemTick();
    if (S.on) stream_end();
    else if (gx_citro_opt_fullflush) C3D_FrameEnd(0);
    else {
        const u32 vb = C.batch.vbo_used * (u32)sizeof(WiiPicaVtx), ib = C.batch.ibo_used * (u32)sizeof(uint16_t);
        if (vb) GSPGPU_FlushDataCache(C.batch.vbo, vb);
        if (ib) GSPGPU_FlushDataCache(C.batch.ibo, ib);
        const u32 vc = (u32)wii_gx_stats()->vc_pool_used;       /* filled anywhere in it, rarely: all of it */
        static uint64_t vc_fills;
        if (vc && vc_fills != wii_gx_stats()->vc_fills) { vc_fills = wii_gx_stats()->vc_fills; GSPGPU_FlushDataCache(g_vc_pool, vc); C.st.flush_bytes += vc; }
        C.st.flush_bytes += vb + ib;
        C3D_FrameEnd(GX_CMDLIST_FLUSH);
    }
    C.fe_end = svcGetSystemTick();
    C.st.fe_ticks += C.fe_end - t0;
    C.st.fe_n++;
}

static void be_copy(void* u, const WiiGxCopy* c, int frame_drawn)
{
    (void)u;
    flush_pending();
    if (C.in_frame) pass_mode();
    if (c->to_xfb) {                      /* what the next frame finds in the EFB if this one is left out */
        if (c->clear_rgb || c->clear_a) memcpy(C.clear_rgba, c->clear_rgba, 4);
        if (c->clear_z) C.clear_z = c->clear_zval;
    }
    if (!C.in_frame || !frame_drawn) {
        if (c->to_xfb) { C.rect_x = c->x; C.rect_y = c->y; C.rect_w = c->w; C.rect_h = c->h; }
        return;
    }
    if (c->to_xfb) {
        present(c);
        C.f_presents++;
        if (!S.pace || !S.on) gx_citro_frames_shown++;       /* else: stream_refresh, when it is on the screen */
        C.lf_merge = gx_citro_opt_merge;
        C.lf_draws = C.f_draws; C.lf_gpu = C.f_gpu; C.lf_copies = C.f_copies; C.lf_presents = C.f_presents; C.lf_dropped = C.f_dropped;
        C.lf_xf = C.f_xf;
        C.f_draws = C.f_gpu = C.f_copies = C.f_presents = C.f_dropped = C.f_xf = 0;
        { u32 *cb, cbs, cbo; GPUCMD_GetBuffer(&cb, &cbs, &cbo); if (S.ok) cbo += (u32)(cb - S.cmd); C.lf_cmd = cbo; if (cbo > C.st.cmd_peak) C.st.cmd_peak = cbo; }
        draw_on_efb();
        if (!c->is_clear && (c->clear_rgb || c->clear_a || c->clear_z)) clear_rect(c);
        frame_end();
        C.in_frame = 0;
        if (C.trim_pool && !S.open) trim_pool();
        C.rect_x = c->x; C.rect_y = c->y; C.rect_w = c->w; C.rect_h = c->h;
        return;
    }
    if (c->tex && c->tex->handle) {
        if (gx_citro_opt_copies) copy_to_tex(c);
        else if (c->tex->data) {          /* --gx-nocopy: grey, stays a linear texture */
            memset(c->tex->data, 0x80, (size_t)c->tex->w * c->tex->h * 4);
            C3D_TexFlush(&((CTex*)c->tex->handle)->tex);
            C.state_valid = 0;
        }
    }
    if (!c->is_clear && (c->clear_rgb || c->clear_a || c->clear_z)) clear_rect(c);
}

static void* be_tex_alloc_mips(void* u, unsigned w, unsigned h, unsigned fmt, unsigned levels, uint8_t** data)
{
    (void)u;
    CTex* t = calloc(1, sizeof *t);
    if (!t) return NULL;
    if (w & (w - 1)) { t->copy_lost = 1; *data = NULL; return t; }       /* wii_gx_efb_row: the first copy makes its VRAM texture (copy_to_tex) */
    /* WII_PICA_TEX_* are GPU_TEXCOLOR values; wii_gx.c fills data in that format (byte layout = tex3ds's) */
    const C3D_TexInitParams p = { .width = (u16)w, .height = (u16)h, .maxLevel = levels, .format = (GPU_TEXCOLOR)fmt, .type = GPU_TEX_2D, .onVram = false };
    if (!C3D_TexInitWithParams(&t->tex, NULL, p)) { free(t); C.st.tex_alloc_failed++; return NULL; }
    t->levels = (int)levels;              /* the filter between levels stays NEAREST: one level a pixel */
    *data = (uint8_t*)t->tex.data;
    const uintptr_t a = (uintptr_t)t->tex.data, e = a + wii_gx_mip_bytes(fmt, w, h, levels);
    if (!C.st.tex_lo || a < C.st.tex_lo) C.st.tex_lo = a;
    if (e > C.st.tex_hi) C.st.tex_hi = e;
    return t;
}

/* an EFB copy's: its texture in VRAM is made by the first copy (copy_to_tex) */
static void* be_copy_alloc(void* u, unsigned w, unsigned h)
{
    (void)u; (void)w; (void)h;
    CTex* t = calloc(1, sizeof *t);
    if (t) t->copy_lost = 1;
    return t;
}
static void* be_tex_alloc(void* u, unsigned w, unsigned h, unsigned fmt, uint8_t** data) { return be_tex_alloc_mips(u, w, h, fmt, 0, data); }

static void be_tex_upload(void* u, void* h)
{
    (void)u;
    CTex* t = (CTex*)h;
    if (!t) return;
    flush_pending();                      /* draws before this change must not be merged with draws after it */
    if (!t->rt) { t->tex.maxLevel = (u8)t->levels; C3D_TexFlush(&t->tex); }   /* CPU cache -> memory, all levels; the bind re-reads it */
    C.state_valid = 0;
}

/* a few texels of a texture in use (wii_gx_tiles.h): nothing else about it has changed */
static void be_tex_update(void* u, void* h, unsigned at, unsigned n)
{
    (void)u;
    const CTex* const t = (const CTex*)h;
    if (!t || t->rt) return;
    write_back((const u8*)t->tex.data + at, n);
    if (gx_citro_opt_use_check) for (int k = 0; k < 2; k++) for (unsigned i = 0; g_use[k] && i < g_nuse[k]; i++)      /* allowed: a tile one step early */
        if (g_use[k][i].p == t->tex.data) g_use[k][i].sum = use_sum(g_use[k][i].p, g_use[k][i].n);
}

static void be_tex_free(void* u, void* h)
{
    (void)u;
    CTex* t = (CTex*)h;
    if (!t) { C.st.null_free++; return; }
    flush_pending();                      /* a WiiGxTex may get a new handle under the same pointer: no merge across */
    px_forget(t);
    t->next_free = C.free_now;            /* the GPU may still read it: delete after the next frame begin */
    C.free_now = t;
    C.state_valid = 0;
}

/* ---------------------------------------------------------------- setup */
/* a uniform of the vertex shader by name (wii_gx_xf_locate): float c index or bool index, count; -1 = absent */
static int dvle_unif(void* user, const char* name, int* count)
{
    const DVLE_s* d = (const DVLE_s*)user;
    for (u32 i = 0; i < d->uniformTableSize; i++) {
        const DVLE_uniformEntry_s* e = &d->uniformTableData[i];
        if (strcmp(d->symbolTableData + e->symbolOffset, name)) continue;
        *count = e->endReg - e->startReg + 1;
        if (e->startReg >= 0x10 && e->startReg < 0x70) return e->startReg - 0x10;
        if (e->startReg >= 0x78 && e->startReg < 0x88) return e->startReg - 0x78;
        return -1;
    }
    return -1;
}

void gx_citro_exit(void)
{
    if (!gx_citro_active()) return;
    if (g_gpu_stuck) { C.on = 0; return; }        /* C3D_Fini would wait for the GPU for ever */
    if (C.in_frame || S.open) { C3D_FrameEnd(0); C.in_frame = 0; S.open = 0; }
    if (S.pace) { S.pace = 0; gfxScreenSwapBuffers(GFX_TOP, false); gspWaitForVBlank(); }     /* our buffers go with the program */
    C3D_Fini();
    C.on = 0;
}

int gx_citro_init(void)
{
    if (!C3D_Init(CMDBUF_BYTES)) return -1;
    C.dvlb = DVLB_ParseFile((u32*)gx_xf_shbin, gx_xf_shbin_size);
    if (!C.dvlb) return -2;
    shaderProgramInit(&C.prog);
    shaderProgramSetVsh(&C.prog, &C.dvlb->DVLE[0]);
    C3D_BindProgram(&C.prog);
    C.xf_ok = !wii_gx_xf_locate(&C.loc, dvle_unif, &C.dvlb->DVLE[0]);
    if (!C.xf_ok) {                       /* pass mode only (CIA 20 behaviour): proj must still be there */
        int n = 0;
        C.loc.proj = dvle_unif(&C.dvlb->DVLE[0], "proj", &n);
        if (C.loc.proj < 0 || n != 4) return -9;
    } else {
        int* b = C.block;
        for (int r = 0; r < 4; r++) *b++ = C.loc.proj + r;
        *b++ = C.loc.pscale; *b++ = C.loc.csel; *b++ = C.loc.cmat; *b++ = C.loc.casel; *b++ = C.loc.cacst;
        for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
            *b++ = C.loc.us[u]; *b++ = C.loc.uo[u]; *b++ = C.loc.up[u]; *b++ = C.loc.up[u] + 1; *b++ = C.loc.up[u] + 2; *b++ = C.loc.uk[u];
        }
        C.nblock = (int)(b - C.block);
        C3D_BoolUnifs[GPU_VERTEX_SHADER] &= (u16)~(1u << C.loc.b_xf);   /* pass mode */
        C3D_BoolUnifsDirty[GPU_VERTEX_SHADER] = true;
    }

    AttrInfo_Init(&C.ai_pass);
    AttrInfo_AddLoader(&C.ai_pass, 0, GPU_FLOAT, 4);          /* pos */
    AttrInfo_AddLoader(&C.ai_pass, 1, GPU_UNSIGNED_BYTE, 4);  /* col */
    AttrInfo_AddLoader(&C.ai_pass, 2, GPU_FLOAT, 2);          /* tc0 */
    AttrInfo_AddLoader(&C.ai_pass, 3, GPU_FLOAT, 2);          /* tc1 */
    AttrInfo_AddLoader(&C.ai_pass, 4, GPU_FLOAT, 2);          /* tc2 */
    C3D_SetAttrInfo(&C.ai_pass);
    C.vbo = linearAlloc(VBO_BYTES);
    if (!C.vbo) return -3;
    C.ibo = linearAlloc(IBO_INDICES * sizeof *C.ibo);
    if (!C.ibo) return -8;
    g_lin_phys = osConvertVirtToPhys(C.vbo) - (u32)C.vbo;
    for (int r = 0; r < 96; r++) C3D_FVUnifDirty[GPU_VERTEX_SHADER][r] = true;   /* sent once: citro3d then sends them again after HOME */
    wii_gx_batch_init(&C.batch, C.vbo, (unsigned)VBO_VERTS, QUAD_RESERVE, C.ibo, IBO_INDICES, &g_batch_ops, NULL);
    C3D_BufInfo* bi = C3D_GetBufInfo();
    BufInfo_Init(bi);
    BufInfo_Add(bi, C.vbo, sizeof(WiiPicaVtx), 5, 0x43210);

    if (!C3D_TexInit(&C.dummy, 8, 8, GPU_RGBA8)) return -7;
    memset(C.dummy.data, 255, 8 * 8 * 4);
    C3D_TexFlush(&C.dummy);
    if (!C3D_TexInit(&C.nothing, 8, 8, GPU_RGBA8)) return -7;
    memset(C.nothing.data, 0, 8 * 8 * 4);
    C3D_TexFlush(&C.nothing);
    C3D_CullFace(GPU_CULL_NONE);          /* the scene's draws set it (apply_state, gx_direct.c), quads do not want it */
    C3D_DepthMap(true, -1.0f, 0.0f);      /* depth = -z_ndc = GX depth / 0xFFFFFF */

    Mtx_Identity(&C.ident);
    C.rect_x = 0; C.rect_y = 0; C.rect_w = 640; C.rect_h = 456;
    C.clear_z = 0xFFFFFF; C.clear_rgba[3] = 255;
    C.last_skipped = 1;                   /* clear the EFB at the first frame */
    memset(&g_be, 0, sizeof g_be);
    g_be.frame_begin = be_frame_begin;
    g_be.draw = be_draw;
    g_be.copy = be_copy;
    g_be.tex_alloc = be_tex_alloc;
    g_be.tex_alloc_mips = be_tex_alloc_mips;
    if (gx_citro_opt_copies) g_be.copy_alloc = be_copy_alloc;
    g_be.tex_upload = be_tex_upload;
    g_be.tex_update = be_tex_update;
    g_be.efb_rows_same = 1;               /* rows of 640 or 1024: 512 texels either way */
    g_be.tex_free = be_tex_free;
    if (C.xf_ok) { g_be.xf_alloc = be_xf_alloc; g_be.xf_draw = be_xf_draw; g_be.vc_pool = be_vc_pool; }
    wii_launcher_gx_backend = &g_be;
    const unsigned long lin = linearSpaceFree(), other = VC_POOL_BYTES + GX_CITRO_TEX_SPARE, room = lin > other ? lin - other : 0;
    wii_launcher_gx_tex_budget = room > GX_CITRO_TEX_BUDGET ? GX_CITRO_TEX_BUDGET : room > GX_CITRO_TEX_LEAST ? room : GX_CITRO_TEX_LEAST;   /* main.c applies --gx-budget after reading args.txt */
    C.on = 1;
    return 0;
}

/* Azahar 2127 shows the first 400 of the 800 columns, twice as wide: the right half of the picture is missing (wauwau's window, 2026-12-23;
 * the picture in memory and on his 2DS is whole): 400 there (snd_ndsp.c knows it). */
/* the EFB's target, 264 rows (--gx-efb-full: 512), and its two textures. 0: no memory for it */
static int efb_make(void)
{
    const int h = efb_pix_h(), rows = gx_citro_opt_efbfull ? EFB_TEX : GXW_ROWS;
    C.efb = C3D_RenderTargetCreate(EFB_TEX, h, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
    if (!C.efb) return 0;
    for (int k = 0; k < 2; k++) {
        C3D_Tex* const t = &C.efb_tex[k];
        *t = C.dummy;                     /* 2D, no smaller levels */
        t->fmt = GPU_RGBA8; t->width = EFB_TEX; t->height = (u16)rows; t->size = EFB_TEX * (u32)rows * 4;
        t->data = (u8*)C.efb->frameBuf.colorBuf + gxw_offset(h, k ? h - rows : 0, rows, EFB_TEX * 4);
    }
    return 1;
}
/* after the options are known, before the first frame: the top screen's columns and the target of that size. 0: no memory for it */
int gx_citro_screen(void)
{
    if (!C.on || C.top) return C.on;
    gxr_init(&g_res);
    if (!efb_make()) { C.on = 0; wii_launcher_gx_backend = NULL; return 0; }
    if (gx_citro_opt_wide == 1 && snd_emulator()) { gx_citro_opt_wide = 0; printf("3DS: an emulator: the top screen in 400 columns (--gx-wide: 800)\n"); }
    C.top = C3D_RenderTargetCreate(SCREEN_H, SCREEN_W, GPU_RB_RGBA8, -1);
    if (!C.top && gx_citro_opt_wide) { gx_citro_opt_wide = 0; C.top = C3D_RenderTargetCreate(SCREEN_H, SCREEN_W, GPU_RB_RGBA8, -1); }
    if (!C.top) { C.on = 0; wii_launcher_gx_backend = NULL; return 0; }
    gfxSetWide(gx_citro_opt_wide != 0);
    for (int k = 0; k < 2; k++) {         /* 800 columns: twice the memory of the picture before, its second half never written so far */
        u16 w, h; u8* const fb = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, &w, &h);
        memset(fb, 0, (size_t)w * h * 3);
        GSPGPU_FlushDataCache(fb, (u32)w * h * 3);
        gfxScreenSwapBuffers(GFX_TOP, false);
        gspWaitForVBlank();
    }
    C3D_RenderTargetSetOutput(C.top, GFX_TOP, GFX_LEFT, DISPLAY_FLAGS);
    return 1;
}
int gx_citro_active(void) { return C.on; }
#include "gx_bench.h"

void gx_citro_print_map(void* file)
{
    FILE* f = (FILE*)file;
    u32 *cb, cbsize, cboff;
    GPUCMD_GetBuffer(&cb, &cbsize, &cboff);
    u16 tw, th, bw, bh;
    const u8* top = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, &tw, &th);
    const u8* bot = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &bw, &bh);
    fprintf(f, "3DS: GX vertex transform: %s (uniforms xfm c%d proj c%d u2k c%d, b_xf b%d)\n",
            C.xf_ok ? (wii_gx_opt_xf ? "GPU (gx_xf.v.pica)" : "CPU (--gx-cpu-xf)") : "CPU (shader uniforms not found)",
            C.loc.xfm, C.loc.proj, C.loc.uk[2], C.loc.b_xf);
    fprintf(f, "3DS: GX memory map: top fb %p (%ux%u, format %d), bottom fb %p (%ux%u, format %d), cmdbuf %p (%lu KB), "
               "VBO %p (%u KB), index buffer %p (%u KB), EFB texture %p, top target %p, dummy %p; linear free %.1f MB, VRAM free %.1f MB\n",
            top, tw, th, (int)gfxGetScreenFormat(GFX_TOP), bot, bw, bh, (int)gfxGetScreenFormat(GFX_BOTTOM),
            (void*)cb, (unsigned long)cbsize * 4 / 1024, (void*)C.vbo, (unsigned)(VBO_BYTES / 1024), (void*)C.ibo,
            (unsigned)(IBO_INDICES * 2 / 1024), C.efb_tex[1].data,
            C.top ? C.top->frameBuf.colorBuf : NULL, C.dummy.data, linearSpaceFree() / 1048576.0, vramSpaceFree() / 1048576.0);
}
const GxCitroStats* gx_citro_stats(void) { sync_stats(); return &C.st; }
