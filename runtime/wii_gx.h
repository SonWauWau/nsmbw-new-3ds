/*
 * wii_gx.h - GX command processor for the 3DS port: decodes the GP command stream (wii_gxfifo.h) and turns every
 * GX draw into a PICA-shaped draw: clip-space vertices with one color and three texture coordinates, a texture
 * combiner program of <= 6 stages, <= 3 textures (tiled RGBA8, the PICA layout), blend / alpha test / depth state.
 * Two backends consume it: citro3d on the 3DS (3ds/launcher/source/gx_citro.c) and a software model of the same
 * PICA pipeline on the host (wii_gx_soft.c, tools/gx_replay.c) to check the result offline against gx_render.py.
 *
 * Decoding (CP/XF/BP registers, vertex formats, transform, lighting, texgen, texture formats) is a port of
 * gx_render.py, the reference model; everything from memory there is from memory here too (see its docstring).
 * GX -> PICA translation (TEV, blend, alpha compare, z) is new here; what is exact and what is approximated is
 * listed at wii_gx_tev_map in wii_gx.c, and every approximation is counted in WiiGxStats.approx[].
 *
 * Clip space handed to the backend ("neutral", not rotated for the 3DS screen):
 *   x_ndc -1..1 = left..right of the last EFB->XFB copy rectangle, y_ndc -1..1 = bottom..top of it,
 *   z_ndc = -(GX 24-bit depth / 0xFFFFFF) in -1..0 (PICA's clip range: depth = -z_ndc, the citro3d default map),
 *   w = GX clip w. Projection and viewport are folded in linearly, so interpolation stays perspective-correct.
 * Guest memory (display lists, vertex arrays, XF indexed loads, textures, TLUTs) is read when the stream is
 * processed (at the VI retrace drain), not when the game issued the command.
 */
#ifndef WII_GX_H
#define WII_GX_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WII_PICA_STAGES   6
#define WII_PICA_TEXUNITS 3

/* PICA enum values, same numbers as libctru's gpu/enums.h (gx_citro.c checks them with static asserts). */
enum { PICA_SRC_PRIMARY = 0x00, PICA_SRC_TEX0 = 0x03, PICA_SRC_TEX1 = 0x04, PICA_SRC_TEX2 = 0x05,
       PICA_SRC_PREVIOUS_BUFFER = 0x0D, PICA_SRC_CONSTANT = 0x0E, PICA_SRC_PREVIOUS = 0x0F };
enum { PICA_OPC_COLOR = 0x00, PICA_OPC_1M_COLOR = 0x01, PICA_OPC_ALPHA = 0x02, PICA_OPC_1M_ALPHA = 0x03,
       PICA_OPC_R = 0x04, PICA_OPC_1M_R = 0x05, PICA_OPC_G = 0x08, PICA_OPC_1M_G = 0x09,
       PICA_OPC_B = 0x0C, PICA_OPC_1M_B = 0x0D };
enum { PICA_OPA_ALPHA = 0x00, PICA_OPA_1M_ALPHA = 0x01, PICA_OPA_R = 0x02, PICA_OPA_1M_R = 0x03,
       PICA_OPA_G = 0x04, PICA_OPA_1M_G = 0x05, PICA_OPA_B = 0x06, PICA_OPA_1M_B = 0x07 };
enum { PICA_REPLACE = 0, PICA_MODULATE = 1, PICA_ADD = 2, PICA_ADD_SIGNED = 3, PICA_INTERPOLATE = 4,
       PICA_SUBTRACT = 5, PICA_MULTIPLY_ADD = 8, PICA_ADD_MULTIPLY = 9 };
enum { PICA_NEVER = 0, PICA_ALWAYS = 1, PICA_EQUAL = 2, PICA_NOTEQUAL = 3, PICA_LESS = 4, PICA_LEQUAL = 5,
       PICA_GREATER = 6, PICA_GEQUAL = 7 };
enum { PICA_BLEND_ADD = 0, PICA_BLEND_SUBTRACT = 1, PICA_BLEND_REVERSE_SUBTRACT = 2 };
enum { PICA_BF_ZERO = 0, PICA_BF_ONE = 1, PICA_BF_SRC_COLOR = 2, PICA_BF_1M_SRC_COLOR = 3, PICA_BF_DST_COLOR = 4,
       PICA_BF_1M_DST_COLOR = 5, PICA_BF_SRC_ALPHA = 6, PICA_BF_1M_SRC_ALPHA = 7, PICA_BF_DST_ALPHA = 8,
       PICA_BF_1M_DST_ALPHA = 9 };
enum { PICA_WRAP_CLAMP = 0, PICA_WRAP_REPEAT = 2, PICA_WRAP_MIRROR = 3 };

typedef struct WiiPicaVtx {          /* 44 bytes, the vertex buffer layout of gx_citro.c */
    float   pos[4];                  /* neutral clip space, see above */
    uint8_t col[4];                  /* RGBA 0..255: the GX color channel the combiner reads as PRIMARY */
    float   tc[WII_PICA_TEXUNITS][2];/* texture unit u's coordinates, already scaled to the padded texture */
} WiiPicaVtx;

typedef struct WiiPicaStage {        /* one texture combiner stage, C3D_TexEnv fields */
    uint8_t src_rgb[3], op_rgb[3], func_rgb, scale_rgb;   /* scale: 0 = 1x, 1 = 2x, 2 = 4x */
    uint8_t src_a[3],   op_a[3],   func_a,   scale_a;
    uint8_t konst[4];                /* RGBA constant of this stage */
} WiiPicaStage;

/* PICA texture formats (GPU_TEXCOLOR values). A decoded GX texture is stored in the smallest of them that holds
 * every one of its texels exactly (wii_gx_pick_format); EFB copies, indirect bakes and the white texture are RGBA8. */
enum { WII_PICA_TEX_RGBA8 = 0, WII_PICA_TEX_RGB8 = 1, WII_PICA_TEX_RGBA5551 = 2, WII_PICA_TEX_RGB565 = 3,
       WII_PICA_TEX_RGBA4 = 4, WII_PICA_TEX_LA8 = 5, WII_PICA_TEX_L8 = 7, WII_PICA_TEX_LA4 = 9, WII_PICA_TEX_L4 = 10,
       WII_PICA_TEX_FORMATS = 14 };

typedef struct WiiGxTex {            /* a decoded texture: tiled in 8x8 Morton tiles, rows bottom-up (PICA) */
    uint32_t w, h;                   /* power of two, 8..1024 */
    uint32_t iw, ih;                 /* GX image size (<= w, h; the padding repeats the edge texels) */
    uint8_t* data;                   /* wii_gx_pica_bytes(fmt, w, h) bytes in PICA format fmt (RGBA8: per texel
                                        A,B,G,R); read a texel with wii_gx_texel */
    uint8_t  fmt;                    /* WII_PICA_TEX_* */
    uint8_t  avg[4];                 /* mean RGBA of the GX image (stands in when no texture unit is left);
                                        white for EFB copies whose content only the GPU has */
    uint8_t  avg_known;              /* avg is the real mean */
    uint8_t  want_px;                /* an EFB copy whose colours a draw needs on the CPU: the backend fills px when it can; 2: with this very copy */
    const uint8_t* px;               /* EFB copy, data NULL: its texels for the CPU, laid out as data would be (RGBA8); NULL: not there */
    uint8_t  px_late;                /* set by the backend with a copy: px will not get this content (it could not be taken now) */
    uint32_t px_tile, px_tile_next;  /* names of px's content / of the next copy into it (wii_gx_tiles.h): the backend hands the second on with want_px 2 */
    uint32_t px_gen, avg_gen;        /* counts the contents of px (or data); of them, the one avg was made from */
    uint64_t id;                     /* what it holds: equal for equal content; 0: not known */
    uint8_t  flat;                   /* 1: every texel is avg (wii_gx_opt_skip) */
    uint8_t  lost;                   /* set by the backend: the last EFB copy into it could not be made */
    uint8_t  part;                   /* 1: alpha is 0 outside texels part_x0..part_x1-1, part_y0..part_y1-1 (EFB copies) */
    int16_t  part_x0, part_y0, part_x1, part_y1;
    uint8_t  levels;                 /* smaller levels behind it in data (tex_alloc_mips), 0..WII_GX_MIPS */
    uint8_t  seam;                   /* WII_GX_SEAM_*: where it repeats, its last texels do not go on in its first ones (wii_gx_seams) */
    uint8_t  want_small;             /* a draw could read smaller levels (wii_gx_tc_inside): made when it is used next */
    void*    handle;                 /* the backend's object */
} WiiGxTex;
#define WII_GX_MIPS 2                /* smaller levels at most: each half as wide and high as the one before, never below 8x8 */

typedef struct WiiPicaTexUnit {
    const WiiGxTex* tex;
    uint8_t wrap_s, wrap_t;          /* PICA_WRAP_* */
    uint8_t linear;                  /* GX mag filter linear */
    uint8_t small;                   /* the texture's smaller levels may be read (wii_gx_small_ok) */
} WiiPicaTexUnit;

enum { WII_PICA_CULL_NONE, WII_PICA_CULL_CW, WII_PICA_CULL_CCW, WII_PICA_CULL_ALL };
typedef struct WiiPicaState {
    int nstages;                     /* 1..6 */
    WiiPicaStage st[WII_PICA_STAGES];
    /* Combiner buffer (PREVIOUS_BUFFER; citro3d C3D_TexEnvBufUpdate / C3D_TexEnvBufColor). From memory of Citra:
     * stage i reads the buffer as it was BEFORE stage i-1 updated it (one stage of delay); stage 0 reads 0, stage 1
     * reads buf_color; bit i of buf_upd_rgb / buf_upd_a (stages 0..3 only) = stage i writes its output into it. */
    uint8_t buf_upd_rgb, buf_upd_a;
    uint8_t buf_color[4];
    int ntex;
    WiiPicaTexUnit tex[WII_PICA_TEXUNITS];
    uint8_t blend_on, blend_eq, blend_src, blend_dst;     /* same factors for color and alpha */
    uint8_t atest_on, atest_func, atest_ref;
    uint8_t ztest_on, zfunc, zwrite;
    uint8_t cull;                    /* triangles left out by the way they are wound on the screen: WII_PICA_CULL_* */
    uint8_t write_rgb, write_a;      /* (blend_on .. write_a: named together, wii_gx.c held_hash) */
    uint8_t pad_[3];                 /* the state is compared as words */
    int16_t sc_x0, sc_y0, sc_x1, sc_y1;                    /* scissor, EFB pixels, [x0,x1) x [y0,y1) */
} WiiPicaState;

typedef struct WiiGxCopy {           /* an EFB copy (BP 0x52) */
    int x, y, w, h;                  /* source rectangle, EFB pixels */
    int to_xfb;                      /* 1: the frame is done (display it); 0: EFB -> texture at dest */
    uint32_t dest;
    unsigned fmt;                    /* EFB -> texture: GX copy format (6 RGBA8, 7 alpha alone, 5 RGB5A3, ..) */
    int half;                        /* EFB -> texture: take every 2nd pixel and row (GX box filter not modelled) */
    WiiGxTex* tex;                   /* EFB -> texture: the texture to fill (iw x ih = the copied image, size after
                                        half; data tiled like a decoded texture), then upload it; NULL if to_xfb or
                                        no storage. The game samples it at its RAM address dest (any format). */
    int clear_rgb, clear_a, clear_z; /* what the clear after the copy resets (0 = nothing) */
    int is_clear;                    /* 1: the rectangle holds the clear values already, the backend need not clear it */
    int cx, cy, cw, ch;              /* the part of the rectangle the clear is needed for (the rest holds the values) */
    int px, py, pw, ph;              /* the part of the rectangle that has to be copied (the rest of the texture is right), EFB pixels */
    uint8_t clear_rgba[4];
    uint32_t clear_zval;             /* 24 bits, same scale as depth = -z_ndc * 0xFFFFFF */
} WiiGxCopy;

/* ---- GPU vertex transform (2026-12-13, after run 19: vertices were ~61% of the world map's frame on the 3DS CPU).
 * For the draws of the fast vertex path (no lights, texgen from position / normal / texcoords) wii_gx.c can hand the
 * backend the GX attributes as stored (byte-swapped into PICA vertex formats, one array per input, indexed attributes
 * de-indexed) and the uniforms of 3ds/launcher/source/gx_xf.v.pica, which then computes what transform() computes.
 * Inputs: v0 position, v1 vertex color (RGBA8), v2..v4 the texgen source of PICA unit 0..2, v5 matrix rows. */
enum { WII_GX_XF_POS, WII_GX_XF_COL, WII_GX_XF_SRC0, WII_GX_XF_SRC1, WII_GX_XF_SRC2, WII_GX_XF_IDX, WII_GX_XF_INPUTS };
enum { WII_GX_XF_BYTE = 0, WII_GX_XF_UBYTE = 1, WII_GX_XF_SHORT = 2, WII_GX_XF_FLOAT = 3 };   /* = GPU_FORMATS */
#define WII_GX_NRM_TOL 0.04f         /* nrm_unit: |n|^2 between 1 - this and 1 + this (8-bit normals are off by up to ~2.7 %) */
#define WII_GX_XF_ROWS 66            /* XF matrix rows mirrored into uniforms: 0..63 + the 2 a 3-row matrix at 63 reads */
typedef struct WiiGxXfInput {
    uint32_t off;                    /* byte offset of the first vertex's value in the draw's data */
    uint8_t fmt, cnt, stride;        /* WII_GX_XF_* format, components 1..4, bytes from one vertex to the next (multiple of 4);
                                        cnt 0: no array, the input reads `fixed` for every vertex */
    uint8_t size;                    /* bytes of one value with its padding (multiple of 4). stride == size (or size 0): an array of its own.
                                        Else all values of a vertex lie together (wii_gx_opt_together): in the order of the inputs, no gaps */
    uint8_t twin;                    /* 1 + the earlier input whose values these are too (two units read the normals; together: they are there
                                        twice, an attribute of the PICA feeds one input), 0: none */
    float fixed[4];
} WiiGxXfInput;
typedef struct WiiGxXf {
    WiiGxXfInput in[WII_GX_XF_INPUTS];
    float view_clip[4][4];           /* row-major: neutral clip space (above) = view_clip * (view position, 1) */
    float pscale[4];                 /* position = v0 * pscale (w 1) */
    float csel[4], cmat[4], casel[4], cacst[4];   /* color: floor((v1 * csel + cmat) * (v1 * casel + cacst) + 0.5) */
    float us[WII_PICA_TEXUNITS][4], uo[WII_PICA_TEXUNITS][4];   /* unit u source = v(2+u) * us + uo */
    float up[WII_PICA_TEXUNITS][3][4];   /* post (dual texgen) matrix rows */
    float uk[WII_PICA_TEXUNITS][4];      /* texcoord = (s, t) / q * uk.xy */
    uint8_t u_on[WII_PICA_TEXUNITS], u_stq[WII_PICA_TEXUNITS], u_dual[WII_PICA_TEXUNITS], u_norm[WII_PICA_TEXUNITS];
    uint8_t nrm_unit;                /* 1: what the units with u_norm normalise are normals of length 1 (every vertex of this
                                        run, within WII_GX_NRM_TOL): wii_xf_fold.c */
    uint8_t nrm_same;                /* 1: the units with u_norm use the same matrix row in every vertex (rows per vertex) */
    uint8_t idx_vtx;                 /* bit c: component c of the matrix rows input is per vertex (the others: fixed[c]) */
    uint8_t has_box;
    float box[6];                    /* has_box: the raw positions (before pscale) lie in min x y z .. max x y z */
    uint32_t nchunk;                 /* has_box: the run in parts (wii_xf_chunk.h), 0: not known */
    const struct WiiXfChunk* chunk;  /* stays as long as the run's data */
    const float* xfm;                /* XF matrix memory as floats: row r = xfm[4r .. 4r+3], r < WII_GX_XF_ROWS */
    uint32_t rows_dirty[3];          /* bit r: row r written since the last xf_draw (all set after init); the backend
                                        must take them even if it drops the draw */
} WiiGxXf;
/* Uniform locations in gx_xf.v.pica (float c index / bool index), read from the SHBIN by name. */
typedef struct WiiGxXfLoc {
    int xfm, proj, pscale, csel, cmat, casel, cacst;
    int us[WII_PICA_TEXUNITS], uo[WII_PICA_TEXUNITS], up[WII_PICA_TEXUNITS], uk[WII_PICA_TEXUNITS];
    int b_fast, b_skin;              /* the short paths (wii_xf_fold.h): bools; their vectors start at proj; b_fast -1: not in this shader */
    int b_xf, b_on[WII_PICA_TEXUNITS], b_stq[WII_PICA_TEXUNITS], b_dual[WII_PICA_TEXUNITS], b_norm[WII_PICA_TEXUNITS];
} WiiGxXfLoc;
/* Fills loc by name through get(user, name, &count) (-1 = absent); 0 = all there with the expected sizes. */
int wii_gx_xf_locate(WiiGxXfLoc* loc, int (*get)(void* user, const char* name, int* count), void* user);
/* x's uniforms except the xfm rows into c[96] (x, y, z, w each) at loc, proj (row-major 4x4, the backend's matrix
 * from neutral clip space to its render target) composed in; the bools (b_xf on) into *b (other bits kept). */
void wii_gx_xf_uniforms(const WiiGxXf* x, const WiiGxXfLoc* loc, const float proj[4][4], float c[96][4], uint16_t* b);
/* 1 (default): the inputs of a vertex lie together in memory (2026-12-23): the PICA fetches every array of a draw by itself, and in the game a
 * vertex cost 6 to 30 times what one does in the start-up test, whose vertices lie together. 0: one array per input, as up to CIA 43. */
extern int wii_gx_opt_together;
/* 1 (default): draws of the fast path go to backend->xf_draw when the backend has it. */
extern int wii_gx_opt_xf;
/* Offline checks only (gx_replay --xf): called after every xf_draw with the CPU path's vertices of the same run. */
extern void (*wii_gx_debug_xf)(const WiiGxXf* x, const uint8_t* data, unsigned nverts, const uint16_t* idx, unsigned nidx,
                               const struct WiiPicaVtx* cpu);

/* What the next guest RAM request (WiiGxRamFn) is for: set by wii_gx.c just before each call (host checks). */
enum { WII_GX_RAM_TEXTURE = 1, WII_GX_RAM_TLUT, WII_GX_RAM_VERTEX, WII_GX_RAM_XF_LOAD, WII_GX_RAM_DLIST };
extern int wii_gx_ram_kind;

typedef struct WiiGxBackend {
    void* user;
    /* First draw of a frame. Return 0 to skip drawing it (frame skip: state is still decoded, no vertices); see wii_gx_opt_redo. */
    /* ... Once it returned 1 the GPU has finished all frames it returned 1 for but the last one, which it may still draw: what that
     * one read must stay as it is. With wii_gx_want_idle it has finished that one too. */
    int   (*frame_begin)(void* user);
    /* One GX draw: its nverts (<= 65535) transformed vertices and a triangle list of nidx indices into them
     * (3 per triangle, each < nverts). Vertices are not repeated: a quad is 4 vertices + 6 indices. */
    void  (*draw)(void* user, const WiiPicaState* st, const WiiPicaVtx* v, unsigned nverts, const uint16_t* idx, unsigned nidx);
    /* EFB copy: to the XFB (frame done) or to c->tex. The clear (c->clear_*) comes after the copy. */
    void  (*copy)(void* user, const WiiGxCopy* c, int frame_drawn);
    /* Texture storage in PICA format fmt (WII_PICA_TEX_*): return the backend handle and set *data to
     * wii_gx_pica_bytes(fmt, w, h) writable bytes; upload after filling. */
    void* (*tex_alloc)(void* user, unsigned w, unsigned h, unsigned fmt, uint8_t** data);
    int   efb_rows_same;             /* 1: a copy's texture has the same storage whether its rows are 640 or 1024 texels (wii_gx_efb_row) */
    void  (*tex_upload)(void* user, void* handle);
    void  (*tex_free)(void* user, void* handle);
    /* GPU transform (both NULL: not offered). xf_alloc: room for `bytes` of vertex data (16-aligned) and nidx u16
     * indices for one xf_draw, or NULL (no room: the draw is dropped). The memory stays as it is until the frame's
     * copy to the XFB: the xf_draw may come later than those of runs allocated after it, or never (wii_gx_opt_skip).
     * xf_draw: a triangle list of nidx indices (< nverts) over nverts vertices whose inputs x describes (arrays in data, from xf_alloc). */
    uint8_t* (*xf_alloc)(void* user, unsigned bytes, unsigned nidx, uint16_t** idx);
    void  (*xf_draw)(void* user, const WiiPicaState* st, const WiiGxXf* x, const uint8_t* data, unsigned nverts,
                     const uint16_t* idx, unsigned nidx);
    /* Vertex cache (wii_gx.c; NULL: none): memory the GPU can read, 16-aligned, *bytes long, kept until shutdown.
     * xf_draw then also gets data / idx inside it, without an xf_alloc before. */
    uint8_t* (*vc_pool)(void* user, size_t* bytes);
    /* NULL: textures have no smaller levels. Else storage as tex_alloc's, wii_gx_mip_bytes(fmt, w, h, levels) long, for a
     * texture with levels > 0 smaller ones (wii_gx_opt_mips; not for EFB copies): a scene drawn small reads fewer texels. */
    void* (*tex_alloc_mips)(void* user, unsigned w, unsigned h, unsigned fmt, unsigned levels, uint8_t** data);
    /* bytes at..at+n of a texture's data were written, in use as it is (wii_gx_tiles.h). NULL: tex_upload instead */
    void  (*tex_update)(void* user, void* handle, unsigned at, unsigned n);
    /* The texture of an EFB copy: a handle whose storage the first copy into it makes (*data stays NULL). NULL: tex_alloc, which asks for w * h * 4
     * bytes the CPU can write, for nothing where copies are made by the GPU (2DS, 2-4: 13447 times there was no room, and the picture was missing). */
    void* (*copy_alloc)(void* user, unsigned w, unsigned h);
} WiiGxBackend;

/* Tiles that move inside a tile sheet (wii_gx_tiles.h): names of rendered pictures (BP 0x74) */
#define WII_GX_TILE_STEPS 64u            /* positions of one turn: name bits 0..5 */
#define WII_GX_TILE_KINDS 2u             /* bit 6: which coin */
#define WII_GX_TILE_NAME 0x7FFFFFu       /* the other bits: which level (it has its own light) */
#define WII_GX_TILE_DRAWN 0x800000u      /* its copy follows */
int wii_gx_tile_known(uint32_t name);    /* 1: its texels are kept, it need not be rendered. Any thread */

/* Vertex cache: the converted vertices + indices of a display list's draws are kept while the guest RAM they came from is
 * unchanged. The Wii's own rule says when it changed: the GPU does not see the CPU's data cache, so the game must flush
 * (DCFlushRange / DCStoreRange), DMA (locked cache) or read from disc whatever the GPU is to read; the launcher reports
 * each of these with wii_gx_touch (any thread; call it after the bytes are written). As a safety net every entry is
 * converted again and compared every WII_GX_VC_RECHECK frames (stats vc_stale: entries that had changed unreported). */
#define WII_GX_PAGE_SHIFT 12
#define WII_GX_PAGES ((0x01E00000u + 0x04000000u) >> WII_GX_PAGE_SHIFT)   /* MEM1 + module RAM, then MEM2 */
#define WII_GX_VC_RECHECK 256u
void wii_gx_touch(uint32_t guest_addr, uint32_t len);
/* The parts of the pool written since the last call, {first byte, bytes} each (GX's thread, between two draws): a backend whose
 * GPU starts before the frame's end writes them back from the CPU's cache first. Returns their number (at most 8);
 * max too small: 0, and they stay. */
unsigned wii_gx_vc_written(uint32_t r[][2], unsigned max);
extern int wii_gx_opt_vcache;        /* 1 (default): used if the backend has vc_pool */
extern int wii_gx_ram_reported;      /* 1: the host reports every change of guest RAM with wii_gx_touch, so a texture whose pages have no new
                                        report is not hashed (re-hashed every WII_GX_VC_RECHECK frames: stats tex_stale). 0 (default): hashed */
extern int wii_gx_opt_state_check;   /* 1: before every run state and plan are made from scratch and compared (tests, slow) */
extern int wii_gx_opt_boxes;         /* 1: WiiGxXf box for every run, not only for those of the vertex cache (tests) */
extern int wii_gx_opt_vc_check;      /* 1: every hit is converted again and compared (tests, slow) */

/* Approximation / unsupported counters (each a draw or event that is not exact on the PICA). */
enum {
    WII_GX_APPROX_TEV_FORM,          /* a GX stage the combiner cannot express exactly (bias, sub, scale 1/2, ...) */
    WII_GX_APPROX_TEV_COMPARE,       /* TEV compare mode: output = d */
    WII_GX_APPROX_TEV_CONST,         /* more distinct constants in one stage than the PICA holds */
    WII_GX_APPROX_TEV_REG,           /* a TEV register read after the combiner lost it */
    WII_GX_APPROX_TEV_STAGES,        /* more than 6 combiner stages needed: the rest dropped */
    WII_GX_APPROX_TEV_SWAP,          /* swap table the combiner operands cannot express */
    WII_GX_APPROX_TEX_UNITS,         /* more than 3 textures in one draw: the extra ones read their mean color */
    WII_GX_APPROX_TEX_EFB,           /* EFB -> texture copy: kept as RGBA (no format conversion, no box filter) */
    WII_GX_APPROX_TEX_FORMAT,        /* texture format/size not decoded or outside RAM: white */
    WII_GX_APPROX_INDIRECT,          /* indirect texturing ignored (a draw with a stage that could not be baked) */
    WII_GX_APPROX_COLOR1,            /* both color channels read in one draw: channel 1 dropped */
    WII_GX_APPROX_ALPHA_CMP,         /* two-sided alpha compare reduced to one test */
    WII_GX_APPROX_BLEND,             /* logic op / factor not on the PICA */
    WII_GX_APPROX_PRIM,              /* lines / points not drawn */
    WII_GX_APPROX_TEXGEN,            /* texgen type/source not handled: (0,0) */
    WII_GX_APPROX_RAM,               /* vertex/normal array, XF load or display list outside RAM */
    WII_GX_APPROX_COUNT
};
extern const char* const wii_gx_approx_names[WII_GX_APPROX_COUNT];

/* Sampled time split of the GX front-end (CIA 19: the GX code was 83-89% of the 3DS CPU at 1.7 frames/s and the
 * frame has ~11000 draws). With wii_gx_clock set (NULL: off) one draw in WII_GX_PROF_EVERY (pseudo-random) is timed
 * phase by phase; every texture check that gets past the per-frame cache hit, every EFB copy and every frame begin
 * is timed. ~2 x 11000 / 64 + ~200 clock reads a frame (a 3DS clock read is an SVC: wii_prof.h). State excludes
 * the texture time inside it (counted under textures). */
enum { WII_GX_PROF_STATE, WII_GX_PROF_CONST, WII_GX_PROF_VERTEX, WII_GX_PROF_INDEX, WII_GX_PROF_BACKEND,
       WII_GX_PROF_TEXTURE, WII_GX_PROF_COPY, WII_GX_PROF_FRAME_BEGIN, WII_GX_PROF_N };
#define WII_GX_PROF_EVERY 64
extern uint64_t (*wii_gx_clock)(void);
extern const char* const wii_gx_prof_names[WII_GX_PROF_N];
typedef struct WiiGxStats {
    uint64_t frames, frames_drawn, draws, tris, verts, bytes;
    uint64_t tex_decoded, tex_hits, tex_bytes_decoded, tex_hashed_bytes;
    uint64_t tex_mips;               /* decoded textures that got smaller levels */
    uint64_t game_left, game_left_late;            /* pictures the game itself did not draw (BP 0x75); told after something was drawn */
    uint64_t tile_blits, tile_writes, tiles_taken;  /* tiles that move in a sheet (wii_gx_tiles.h): asked for, written, rendered pictures kept */
    uint64_t tex_held;               /* bytes of storage the decoded textures hold now, smaller levels included */
    uint64_t tex_pica_fmt[WII_PICA_TEX_FORMATS];   /* decoded textures by the PICA format they were stored in */
    uint64_t tex_alloc_failed;       /* backend had no storage: the texture is drawn white */
    uint64_t approx[WII_GX_APPROX_COUNT];
    uint32_t bad_opcode;             /* unknown opcodes at the top level: the stream position is lost, the rest
                                        of that buffer is dropped (counted in bytes_dropped) */
    uint64_t bytes_dropped;
    uint64_t dl_unparsed;            /* called display lists with an unknown opcode (changed in RAM): rest skipped */
    uint64_t efb_copies, efb_tex_bytes;   /* EFB -> texture copies; storage they hold now */
    uint64_t ind_baked, ind_bake_hits, ind_bake_bytes;   /* indirect stages baked into a texture / found cached */
    uint64_t prof_raw[WII_GX_PROF_N];   /* wii_gx_clock ticks per WII_GX_PROF_* phase: draw phases of sampled draws only */
    uint64_t prof_draws, prof_sampled;   /* draws that reached the backend path / of them timed */
    uint64_t vtx_fast, vtx_ref;      /* vertices through the fast vertex path / the reference (wii_gx.c) */
    uint64_t plan_builds;            /* fast path plans built (state changes before a draw) */
    uint64_t plan_hits;              /* plans that were there already (plan_get) */
    uint64_t vtx_check_bad, plan_stale;   /* wii_gx_opt_vtx_check: vertices that differ from the reference; draws
                                             whose cached plan differed from a fresh one */
    uint64_t vtx_xf, xf_draws, xf_dropped, xf_fallback;   /* GPU transform: vertices / runs handed to xf_draw; runs
                                             dropped (xf_alloc had no room); runs it could not take (CPU path) */
    uint64_t vc_hits, vc_hit_verts, vc_fills, vc_changed;   /* vertex cache: runs drawn from it, their vertices; runs
                                             converted into it; entries whose RAM was reported changed */
    uint64_t tex_quiet, tex_checks, tex_stale;   /* texture checks skipped: no report / hashed all the same / of those changed unreported */
    struct { uint32_t addr, frame; uint16_t w, h, fmt; } stale[4];     /* ... the last ones */
    uint64_t vc_checks, vc_stale;    /* entries converted again and compared / of them different (unreported change) */
    uint64_t vc_resets, vc_full;     /* pool emptied; fills that found no room */
    uint64_t vc_pool_used, vc_pool_bytes;
    uint64_t state_updates, tev_kept;   /* states made from the registers / of them with the TEV map kept */
    uint64_t state_checks, state_stale; /* wii_gx_opt_state_check: runs compared / of them different from a fresh state + plan */
    uint64_t xf_nonfinite;           /* NaN / infinite matrix, projection, viewport values the game sent, taken as 0 */
    uint64_t redone, redo_failed, redo_bytes;   /* wii_gx_opt_redo: left-out frames drawn after all / not possible; most bytes kept of one */
    uint64_t drop_runs;              /* runs with more than 3 textures */
    uint64_t dead_draws;             /* wii_gx_opt_skip: runs not drawn because no pixel can change */
    uint64_t copies_flat, copies_same, clears_saved;   /* EFB -> texture copies of one colour / that would fill the texture with what it holds, not
                                        made; clears of what is clear */
    uint64_t runs_unseamed;          /* runs that show a texture once and may therefore read its smaller levels (wii_gx_tc_inside) */
    uint64_t copies_part, runs_cut;  /* copies of the changed part only; runs kept to the part of a copy that is not transparent */
    uint64_t held_draws, held_drawn; /* runs beside the picture held back until a copy needs them / of them drawn */
    uint64_t copies_dropped;         /* pictures of old EFB copies given back because there was no room for a new one (wii_gx_copy_no_room) */
    uint64_t copies_other;               /* copies into the second texture of their address (wii_gx_opt_copy_two) */
    uint64_t copies_lost;            /* of a left-out frame, to an address without a copy lately, and not made after all: the picture stays whatever
                                        its memory held */
    uint32_t redo_last[3], lost_last[3];        /* the last one of each: address, width << 16 | height, frame */
} WiiGxStats;

/* Estimated ticks per phase between two stats snapshots (prev may be NULL = since init): sampled draw phases are
 * scaled by draws / sampled draws, the other phases are exact. */
void wii_gx_prof_estimate(const WiiGxStats* now, const WiiGxStats* prev, double out[WII_GX_PROF_N]);

/* ram(addr, len) -> host pointer to [addr, addr+len) of guest RAM, or NULL. Any len (whole textures, display
 * lists and vertex arrays). It must be linear: if ram(a, n) = h then ram(a + d, m) = h + d for every d + m <= n
 * (the fast vertex path asks once for an array's whole range and indexes into it). */
typedef const uint8_t* (*WiiGxRamFn)(uint32_t addr, uint32_t len);

void wii_gx_init(const WiiGxBackend* be, WiiGxRamFn ram, size_t tex_budget_bytes);
void wii_gx_shutdown(void);
/* Feeds GP stream bytes (whole stream, in order; a command cut at the end is kept for the next call). */
void wii_gx_run(const uint8_t* data, size_t len);
/* 1 (default): a frame the backend left out (frame_begin returned 0) is run again when it copies the EFB to an address that has
 * had no copy lately: the game takes such a picture once. frame_begin then comes a second time with wii_gx_must_draw = 1: draw it,
 * whatever it takes (0 = impossible). */
extern int wii_gx_opt_redo, wii_gx_must_draw, wii_gx_want_idle;
/* A backend sets this in frame_begin (which then returns 1) when it has cleared its whole EFB to the last picture's clear values
 * although that picture was drawn: gx_citro.c does when the EFB gets another number of pixels (gx_res.h). */
extern int wii_gx_efb_anew;
/* A backend sets this when it found no room for the picture of an EFB copy: at the begin of the next picture the copy that was not used for the
 * longest time, at least WII_GX_COPY_STALE pictures, is given back (they are kept until 64 other addresses were copied to: levels ago). */
#define WII_GX_COPY_STALE 60u
extern int wii_gx_copy_no_room;
/* Texels in a row of the texture behind an EFB copy of 513 to 640 pixels: 1024 (a power of two: the copy fills 5/8 of it) or 640 (all of
 * it). A backend that holds such a row in 512 texels (gx_copysize.h) has 320 of them for the picture with the first, 512 with the second. */
extern unsigned wii_gx_efb_row;
/* 1 (default): work that changes no pixel of the picture is not handed to the backend: runs whose pixels all fail the alpha test or blend
 * with alpha 0, copies of a part of the EFB that holds one colour (the texture then reads as that colour), clears of what is clear, and
 * the small textures the game draws beside the picture in every frame when they come out as last time (light maps, animated tiles).
 * Needs a backend that keeps draws inside the scissor (WiiPicaState sc_*). */
extern int wii_gx_opt_skip;
/* 1 (default): the GX cull mode (WiiPicaState cull); 0: both sides of every triangle are drawn (CIA 40 and before) */
extern int wii_gx_opt_cullface;
/* 1 (default): runs of the vertex cache get parts (WiiGxXf chunk) and name equal vertices once, so the GPU finds more of them in its cache */
extern int wii_gx_opt_chunks, wii_gx_opt_unify;
/* 1 (default): a kept run's vertices and triangles in an order the GPU reads well (wii_xf_order.h) */
extern int wii_gx_opt_order;
const WiiGxStats* wii_gx_stats(void);
void wii_gx_print_stats(void* file /* FILE* */);

/* ---- pieces exposed for the tests ---- */
/* GX texture -> RGBA8 linear (iw*ih*4, R,G,B,A per texel), exactly gx_render.decode_texture. pal: 16-bit
 * palette entries already converted to RGBA (NULL if not a palette format). Returns 0 for an unknown format. */
int  wii_gx_decode_texture(const uint8_t* src, unsigned fmt, unsigned w, unsigned h, const uint8_t (*pal)[4],
                           uint8_t* out);
size_t wii_gx_texture_bytes(unsigned fmt, unsigned w, unsigned h);   /* 0 if unknown format */
void wii_gx_pal_entry(uint16_t v, unsigned tlut_fmt, uint8_t out[4]);
/* RGBA8 linear (iw x ih) -> PICA tiled (w x h, powers of two), rows flipped, edge texels repeated. */
void wii_gx_tile_rgba8(const uint8_t* lin, unsigned iw, unsigned ih, uint8_t* tiled, unsigned w, unsigned h);
/* The same into PICA format fmt. Exact only for texels that format holds (wii_gx_pick_format). */
void wii_gx_tile(const uint8_t* lin, unsigned iw, unsigned ih, uint8_t* tiled, unsigned w, unsigned h, unsigned fmt);
/* Bits per texel of PICA format fmt; bytes of a w x h texture in it. */
unsigned wii_gx_pica_bits(unsigned fmt);
size_t wii_gx_pica_bytes(unsigned fmt, unsigned w, unsigned h);
/* Smaller levels ("mipmaps"): at most wii_gx_opt_mips (default WII_GX_MIPS; 0: none) for a w x h texture; bytes of a texture
 * with them; the levels themselves, written behind a w x h texture at tiled: every texel is the mean of 2x2 of the level before
 * (edge texels repeated), rounded to what fmt can hold. lin (iw x ih RGBA8; w, h = these rounded up to powers of two) is
 * overwritten. */
extern int wii_gx_opt_mips;
/* An address that gets copies of two sizes in every frame keeps a texture for each (default 1; 0: made anew every time, up to CIA 44) */
extern int wii_gx_opt_copy_two;
/* May a draw read them? Only the scene's (depth test on; menus and text are flat: the linear filter halves them exactly), only with
 * the linear filter (the nearest one may look up single texels), and not a cut-out (blending or alpha test) whose texture repeats:
 * the smaller levels blend its last row into its first one, a line in the sky above every hill of level 1-1. */
static inline int wii_gx_small_ok(int linear, int ztest, int cutout, int clamped) { return linear && ztest && (clamped || !cutout); }
/* ... unless the last rows (columns) are like the first ones (CIA 45): then there is no line to be seen, and most cut-outs are of this kind (a
 * tree or a bush with nothing round it). Compared are the texels of the smallest level, 1 << WII_GX_MIPS wide: their means may differ by
 * WII_GX_SEAM_TOL. _S, _T: in alpha; << WII_GX_SEAM_ANY: in any value (for blending that does not go by the texture's alpha). A mirrored
 * axis has no seam. */
enum { WII_GX_SEAM_S = 1, WII_GX_SEAM_T = 2, WII_GX_SEAM_ANY = 2 };
#define WII_GX_SEAM_TOL 16
unsigned wii_gx_seams(const uint8_t* lin, unsigned w, unsigned h);       /* lin: w x h RGBA8 */
extern int wii_gx_opt_seams;                                             /* default 1; 0: no cut-out that repeats, up to CIA 44 */
/* ... and a draw that shows a texture with seams once (its coordinates stay in 0..1) does not have to repeat it: such a run is sent with the
 * axis clamped and may read the smaller levels too. 1: with sources v(2+u) in box (raw, min s t, max s t) the coordinates of unit u stay in
 * -tol[a] .. 1 + tol[a] along the axes in the mask (1 s, 2 t). x: as it goes to xf_draw. */
struct WiiGxXf;
int wii_gx_tc_inside(const struct WiiGxXf* x, int u, const float box[4], unsigned axes, const float tol[2]);
unsigned wii_gx_mip_levels(unsigned w, unsigned h);
size_t wii_gx_mip_bytes(unsigned fmt, unsigned w, unsigned h, unsigned levels);
void wii_gx_tile_mips(uint8_t* lin, unsigned iw, unsigned ih, uint8_t* tiled, unsigned w, unsigned h, unsigned fmt, unsigned levels);
/* The smallest PICA format that holds all n RGBA8 texels (R,G,B,A) exactly, as the PICA expands its fields:
 * 4 bits v*17, 5 bits v<<3|v>>2, 6 bits v<<2|v>>4, 1-bit alpha 0/255, L formats R=G=B. Never A4/A8 (their colour
 * is not certain), HILO8 or ETC1. Also returns the mean RGBA (rounded) in avg if avg is not NULL. */
unsigned wii_gx_pick_format(const uint8_t* lin, size_t n, uint8_t avg[4]);
/* Texel (x, y) of t, y counted from the TOP as GX sees it, as the PICA reads it: R, G, B, A. */
void wii_gx_texel(const WiiGxTex* t, unsigned x, unsigned y, uint8_t rgba[4]);
/* 0: every decoded texture is RGBA8 (before 2026-12-13; A/B checks). Default 1. */
extern int wii_gx_opt_small_formats;
/* Vertex path. wii_gx_opt_fast_vtx 0: every vertex through the reference (one at a time, before 2026-12-13; A/B
 * checks). wii_gx_opt_vtx_check 1: every fast draw is also run through the reference and compared bit for bit, and
 * its cached plan with a fresh one (stats vtx_check_bad, plan_stale; tests, slow). */
extern int wii_gx_opt_fast_vtx, wii_gx_opt_vtx_check;
/* 1 (default): consecutive draws of one vertex format with no other command between them are one backend draw (one
 * plan check, one vertex pass, one be.draw with the same triangles in the same order). 0: one backend draw per GX
 * draw (A/B checks; gx_replay --owner and --trace need it). */
extern int wii_gx_opt_runs;
/* PICA texel (x, y) with y counted from the TOP of the image as GX sees it -> byte offset in the tiled data. */
size_t wii_gx_tiled_offset(unsigned x, unsigned y, unsigned w, unsigned h);

/* GX TEV state (BP registers) -> combiner program (out->nstages, out->st). Also assigns the (texmap, texcoord)
 * pairs the stages read to PICA units 0..2 (map->unit_map_*, map->ntex; out->tex[] is left to the caller) and
 * picks the color channel for PRIMARY. map->exact = 0 if anything was approximated (counted in approx[]). */
typedef struct WiiGxTevMap {
    int ntex;
    uint8_t unit_map_texmap[WII_PICA_TEXUNITS], unit_map_texcoord[WII_PICA_TEXUNITS];
    int ras_chan;                    /* which GX color channel goes to PRIMARY (0 or 1) */
    int exact;
    int ndrop;                       /* textures past the 3 units: they read a constant (WiiGxTevExtra tex_avg) */
    uint8_t drop_texmap[4], drop_texcoord[4];
} WiiGxTevMap;
/* More inputs of the mapping (NULL = none of them). */
typedef struct WiiGxTevExtra {
    const uint8_t (*stage_tex)[2];   /* NULL, or per GX stage 0xFF or a (texmap, texcoord) pair replacing the stage's
                                        own (texmap >= 8: a baked indirect texture, see wii_gx.c) */
    int ind_done;                    /* indirect stages are taken care of (not counted) */
    uint8_t tex_avg[8][4];           /* mean RGBA of texmaps 0..7: read for a texture left out (more than 3) */
    uint8_t avg_known;               /* bit t: tex_avg[t] is the real mean (else it is a white guess, EFB copies) */
} WiiGxTevExtra;
/* With more than 3 (texmap, texcoord) pairs the ones left out read a constant: first those used only in color
 * whose mean is known, then color-only ones, last those that feed alpha (alpha decides what is visible). */
void wii_gx_tev_map(const uint32_t bp[256], const uint32_t kregs[8], unsigned ntexgen, const WiiGxTevExtra* ex,
                    WiiPicaState* out, WiiGxTevMap* map, uint64_t approx[WII_GX_APPROX_COUNT]);
/* Offline checks only (tools/gx_replay --tev-check): called for every draw handed to the backend, NULL = off.
 * verts = the draw's nverts vertices (as the backend gets them); its first triangle is verts[0], [1], [2]. */
extern void (*wii_gx_debug_draw)(const uint32_t bp[256], const uint32_t kregs[8], unsigned ntexgen,
                                 const WiiPicaState* st, const WiiGxTevMap* map, unsigned prim, unsigned count,
                                 const WiiPicaVtx* verts, unsigned nverts);

#ifdef __cplusplus
}
#endif
#endif
