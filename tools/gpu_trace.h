/* gpu_trace.h - one frame as the PICA gets it (gx_replay --gpu-trace), read by tools/gpu_cost.c. Same build, same machine only. */
#ifndef GPU_TRACE_H
#define GPU_TRACE_H
#include "../wii_gx.h"
enum { GPU_TRACE_TEX = 1, GPU_TRACE_DRAW = 2, GPU_TRACE_COPY = 3 };
typedef struct { char magic[8]; uint32_t state_size, vtx_size, xf_size, copy_size; } GpuTraceHead;   /* the sizes: a file of another build is refused */
typedef struct { uint32_t kind, id, w, h, iw, ih, fmt, bytes; } GpuTraceTex;            /* + bytes of texels */
typedef struct { uint32_t kind, nv, ni, tex[WII_PICA_TEXUNITS]; int32_t rect[4]; uint64_t instr; WiiPicaState st; uint32_t has_x; WiiGxXf x; float xfm[WII_GX_XF_ROWS][4]; } GpuTraceDraw;
   /* + nv vertices, ni (even) indices; x (GPU transform draws): its xfm pointer is not valid, the rows are xfm[] */
typedef struct { uint32_t kind, tw, th, iw, ih; WiiGxCopy c; } GpuTraceCopy;
#endif
