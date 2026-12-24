/*
 * wii_trace.h - guest call stack for bring-up, kept without touching XenonRecomp.
 *
 * Every recompiled function starts with PPC_FUNC_PROLOGUE(). When the recompiled files are
 * compiled with
 *     -include wii_trace.h -DWII_TRACE_RECOMP
 * this header pulls in ppc_config.h/ppc_context.h first (both are #pragma once, so the later
 * include from ppc_recomp_shared.h is skipped) and then redefines the prologue to push the
 * function's own name (__func__, e.g. "__imp__sub_80004000") on a shadow stack. A destructor
 * pops it on every return path. Cost: one store and two increments per guest call.
 *
 * Single host thread only for now (plain globals, not thread_local). Tail calls keep the
 * caller's frame, so the printed stack can show one extra frame compared to real PPC.
 */
#ifndef WII_TRACE_H
#define WII_TRACE_H

#include <stdint.h>
#include <stdio.h>

#define WII_TRACE_MAX 4096u

#ifdef __cplusplus
extern "C" {
#endif
extern const char* wii_trace_names[WII_TRACE_MAX];
extern unsigned    wii_trace_depth;      /* may exceed WII_TRACE_MAX: deeper names are not stored */
extern unsigned long long wii_trace_calls;   /* total guest calls seen, for progress reports */
/* Deepest guest call stack seen (any fiber; for the 3DS stack budget): its depth and its names, outermost first
 * (only the first WII_TRACE_MAX stored). Updated by wii_trace_new_max when a call goes deeper than ever. */
extern unsigned    wii_trace_max_depth;
extern const char* wii_trace_deepest[WII_TRACE_MAX];
void wii_trace_new_max(void);
/* While nonzero, every guest call is printed (indented by depth) and the counter is decremented. */
extern unsigned long long wii_trace_log_calls;
void wii_trace_log(const char* name);
/* Called when a guest function returns with a different r1 than it was entered with (a broken
 * return path: guest stack frames are off from then on). Default prints once per function. */
extern void (*wii_trace_r1_hook)(const char* name, uint32_t r1_in, uint32_t r1_out);
void wii_trace_r1_mismatch(const char* name, uint32_t r1_in, uint32_t r1_out);

/* Name of frame i counted from the top (0 = innermost), "__imp__" stripped. "?" if not stored. */
const char* wii_trace_frame(unsigned i);
/* "a <- b <- c" for the innermost max_frames frames into buf. Returns buf. */
char* wii_trace_chain(char* buf, unsigned buflen, unsigned max_frames);
/* One frame per line, innermost first. */
void  wii_trace_print(FILE* f, unsigned max_frames);
#ifdef __cplusplus
}

struct WiiTraceFrame {
    explicit WiiTraceFrame(const char* name) noexcept
    {
        if (wii_trace_depth < WII_TRACE_MAX) wii_trace_names[wii_trace_depth] = name;
        wii_trace_depth++;
        wii_trace_calls++;
        if (wii_trace_depth > wii_trace_max_depth) wii_trace_new_max();
        if (wii_trace_log_calls) wii_trace_log(name);
    }
    /* Also checks that the function returns with the r1 it was entered with. */
    WiiTraceFrame(const char* name, const uint32_t* r1) noexcept : WiiTraceFrame(name)
    {
        r1_ = r1; r1_in_ = *r1;
    }
    ~WiiTraceFrame()
    {
        if (r1_ && *r1_ != r1_in_) wii_trace_r1_mismatch(wii_trace_depth <= WII_TRACE_MAX ? wii_trace_names[wii_trace_depth - 1] : "?", r1_in_, *r1_);
        wii_trace_depth--;
    }
    const uint32_t* r1_ = nullptr;
    uint32_t r1_in_ = 0;
    WiiTraceFrame(const WiiTraceFrame&) = delete;
    WiiTraceFrame& operator=(const WiiTraceFrame&) = delete;
};
#endif

#if defined(WII_TRACE_RECOMP) && defined(__cplusplus)
#include "ppc_config.h"
#include "ppc_context.h"
#undef PPC_FUNC_PROLOGUE
#define PPC_FUNC_PROLOGUE() WiiTraceFrame wii_trace_frame_(__func__, &ctx.r1.u32); (void)base
#endif

#endif
