/*
 * wii_pica_vsh.h - host model of the 3DS PICA200 vertex pipeline, for offline checks of the shaders gx_citro.c
 * runs (3ds/launcher/source/ *.v.pica): a SHBIN loader, a vertex shader interpreter and the vertex attribute loader.
 * Not used on the 3DS. Tests: test_wii_pica_vsh.sh (instructions against hand-computed results) and gx_replay --xf
 * (the GPU vertex transform against wii_gx.c's CPU transform).
 *
 * Semantics are Azahar's (the emulator wauwau tests in), from its source (src/video_core/shader/shader_interpreter.cpp,
 * vertex_loader.cpp, 2026-12-13 reading):
 *   arithmetic in float32 (Azahar keeps f24 values as float32; real hardware has 16-bit mantissas: NOT modelled);
 *   MUL / DP / MAD products that come out NaN from non-NaN operands are 0 (inf * 0 = 0); MAD = round(a*b) + c;
 *   DP sums left to right from 0; MAX = a > b ? a : b, MIN = a < b ? a : b; RCP / RSQ / EX2 / LG2 of src1.x;
 *   MOVA truncates toward zero (x, y); relative addressing applies to float uniforms only: index (c + a) & 0x7F,
 *   >= 96 reads (1, 1, 1, 1);
 *   IFU/IFC/CALL/CALLU/CALLC/LOOP/JMPU/JMPC as Azahar's call stack (16 deep here, an error past that);
 *   vertex loader: per attribute BYTE / UBYTE / SHORT / FLOAT, little-endian, not normalized; components past the
 *   attribute's count read (0, 0, 0, 1) by position; fixed (default) attributes as given.
 *
 * Rules of the real PICA that Azahar does not enforce (3dbrew GPU/Pitfalls; hardware run 7, New 2DS XL, CIA 37) are errors here:
 *   every component of an output in the output table is written exactly once (-35 twice, -36 never), no MOVA right after a MOVA (-37).
 */
#ifndef WII_PICA_VSH_H
#define WII_PICA_VSH_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define PICA_VSH_MAX_CODE 512
#define PICA_VSH_MAX_OPDESC 128
#define PICA_VSH_MAX_UNIF 64
#define PICA_VSH_MAX_CONST 96

/* output semantics of the DVLE output table (libctru shbin.h) */
enum { PICA_OUT_POSITION = 0, PICA_OUT_NORMALQUAT = 1, PICA_OUT_COLOR = 2, PICA_OUT_TEXCOORD0 = 3,
       PICA_OUT_TEXCOORD0W = 4, PICA_OUT_TEXCOORD1 = 5, PICA_OUT_TEXCOORD2 = 6, PICA_OUT_VIEW = 8 };

typedef struct PicaShbin {
    uint32_t code[PICA_VSH_MAX_CODE]; unsigned ncode;
    uint32_t opdesc[PICA_VSH_MAX_OPDESC]; unsigned nopdesc;
    unsigned main_off, endmain_off;
    struct { uint8_t type, id; float f[4]; uint32_t raw[4]; } cst[PICA_VSH_MAX_CONST]; unsigned ncst;   /* type 0 bool, 1 int, 2 float */
    struct { uint16_t type, reg; uint8_t mask; } out[16]; unsigned nout;
    struct { char name[48]; uint16_t start, end; } unif[PICA_VSH_MAX_UNIF]; unsigned nunif;   /* reg: 0x10+ float, 0x70+ int, 0x78+ bool */
} PicaShbin;

/* Parses DVLE number `dvle` of a SHBIN. 0 = ok, else a negative error (and a message in err). */
int pica_shbin_parse(PicaShbin* s, const uint8_t* data, size_t len, unsigned dvle, char* err, size_t errlen);
int pica_shbin_load(PicaShbin* s, const char* path, unsigned dvle, char* err, size_t errlen);
/* A uniform by name: float c index (0..95), int index (0..3) or bool index (0..15) in *index, its register count in
 * *count; returns 'f', 'i', 'b' or 0 if absent. */
int pica_shbin_uniform(const PicaShbin* s, const char* name, int* index, int* count);

/* f24 (as stored in SHBIN constants and the GPU) <-> float */
float pica_f24_to_f32(uint32_t v);

typedef struct PicaVshUniforms {
    float f[96][4];
    uint16_t b;                      /* bit n = b<n> */
    uint8_t i[4][4];
} PicaVshUniforms;
/* The program's own constants (.constf / .setb / .seti) over u, as citro3d's C3D_BindProgram does. */
void pica_vsh_apply_consts(const PicaShbin* s, PicaVshUniforms* u);

/* 0 (default): results in float32 as Azahar. 1 / 2: every result rounded to the 16 mantissa bits of the real PICA (to nearest /
 * cut; which one it does is not known). The caller rounds the uniforms and attributes (pica_f24_round). */
extern int pica_vsh_f24;
float pica_f24_round(float f, int mode);

typedef struct PicaVshStats { uint64_t instr, runs; } PicaVshStats;
/* Runs main for one vertex: in = v0..v15, out = o0..o15 (untouched components keep what the caller put there).
 * Returns 0, or a negative error with a message in err (unknown opcode, stack overflow, runaway program). */
int pica_vsh_run(const PicaShbin* s, const PicaVshUniforms* u, const float in[16][4], float out[16][4],
                 PicaVshStats* st, char* err, size_t errlen);
/* out registers by semantic: for each of the 4 components of semantic `sem`, the value (0 if not written) */
void pica_vsh_output(const PicaShbin* s, const float out[16][4], unsigned sem, float v[4]);

/* Vertex attribute loader. fmt: 0 BYTE, 1 UBYTE, 2 SHORT, 3 FLOAT (GPU_FORMATS); cnt 1..4. Components past cnt get
 * pica_attr_fill (0, 0, 0, 1 as Azahar; gx_replay --xf-fill sets other values: the hardware's fill is not known, the
 * xf shader must not depend on it). */
extern float pica_attr_fill[4];
void pica_load_attr(const uint8_t* p, unsigned fmt, unsigned cnt, float v[4]);

#ifdef __cplusplus
}
#endif
#endif
