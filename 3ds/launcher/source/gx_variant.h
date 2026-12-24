/* gx_variant.h - start-up test of the GPU vertex transform, pure so the host can test it (test_gx_variant.c); main.c
 * drives it once per retrace on the static strap screen (stable from ~retrace 50 until the scripted A press at 300).
 *
 * Hardware run 7 (New 2DS XL, CIA 37, 2026-12-22): the old test ran every layout one after the other. The first drew
 * nothing (shader fault, gx_xf.v.pica), the second (stride 0) stopped the GPU for good: white screen, sound on. So now
 *   - the CPU transform draws until the test, then the reference picture is taken;
 *   - the first way whose picture equals the reference stays and NOTHING else is tried (order: the fastest, then what is
 *     known to be right on the 2DS, 0d in hardware run 8, then the others);
 *   - a stopped GPU ends the test and is written to log.txt ("GXTEST hang 0d"); the next start reads the old log and
 *     leaves that way out, down to the CPU transform (which drew right in hardware runs 6 and 7). The lines are
 *     repeated in the new log, so it stays known until a different build runs. A "try" without a result (the whole
 *     console stopped) counts as a stop, one ended with START + SELECT ("GXTEST quit") does not. */
#ifndef GX_VARIANT_H
#define GX_VARIANT_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct GxvWay { const char* id; int layout, direct, fold, stream; const char* what; } GxvWay;
#define GXV_N 4                       /* a fifth could stop the GPU too late to be noticed before GXV_LAST (test_gx_variant.c) */
static const GxvWay gxv_ways[GXV_N] = {
    {"0s", 0, 1, 1, 1, "short shader paths, frame sent in parts"},                   /* CIA 39 (wii_xf_fold.h, gx_stream.h) */
    {"0f", 0, 1, 1, 0, "short shader paths, commands written directly"},
    {"0d", 0, 1, 0, 0, "L0 fixed attributes, commands written directly"},            /* right on the 2DS: hardware run 8 */
    {"0c", 0, 0, 0, 0, "L0 fixed attributes, commands by citro3d"},
};
#define GXV_FIRST 80u                 /* the reference starts */
#define GXV_SETTLE 22u                /* retraces between a switch and its probe: both LCD buffers and the GX thread's queue */
#define GXV_LATE 120u                 /* no probe result this long after its request: not drawn. Longer than a stopped GPU
                                         takes to be noticed (gx_citro.c GPU_STUCK_MS 1500 = 90 retraces at 60/s) */
#define GXV_LAST 290u                 /* over at the latest here: the script presses A at 300 */
#define GXV_SIG (40 * 24)             /* gx_citro.h GX_CITRO_SIG_N */
#define GXV_CPU (-1)

enum { GXV_IDLE, GXV_REF, GXV_TRY, GXV_DONE };                    /* state */
enum { GXV_NOTHING = 0, GXV_SWITCH = 1, GXV_PROBE = 2, GXV_RESULT = 4, GXV_END = 8 };   /* what gxv_step asks for (bits) */
enum { GXV_R_NONE, GXV_R_OK, GXV_R_NOT_DRAWN, GXV_R_NO_PROBE, GXV_R_HANG, GXV_R_SKIPPED };

typedef struct GxvTest {
    int state, way;                   /* way: under test, at the end the one that stays (GXV_CPU: none) */
    unsigned from;                    /* the current picture's first retrace; its probe: from + GXV_SETTLE */
    int skip[GXV_N];                  /* from gxv_parse */
    int ref_ok, ref_content;
    uint8_t ref[GXV_SIG];
    int result[GXV_N]; double diff[GXV_N]; int dmax[GXV_N], content[GXV_N];
    int last;                         /* GXV_RESULT: the way result[] was just written for */
} GxvTest;

static inline double gxv_diff(const uint8_t* a, const uint8_t* b, int* maxd)
{
    long sum = 0; int mx = 0;
    for (int i = 0; i < GXV_SIG; i++) { const int d = abs((int)a[i] - (int)b[i]); sum += d; if (d > mx) mx = d; }
    *maxd = mx;
    return (double)sum / GXV_SIG;
}

/* the next way that is not left out, from k on; none: the CPU transform and the end */
static inline int gxv_next(GxvTest* t, int k, unsigned count)
{
    while (k < GXV_N && t->skip[k]) { t->result[k] = GXV_R_SKIPPED; k++; }
    if (k >= GXV_N || count + GXV_SETTLE + 3 > GXV_LAST) { t->way = GXV_CPU; t->state = GXV_DONE; return GXV_SWITCH | GXV_END; }
    t->way = k; t->from = count; t->state = GXV_TRY;
    return GXV_SWITCH;
}

/* Once per retrace. have: the probe asked for at retrace from + GXV_SETTLE is there (content, sig); stuck: the GPU
 * stopped. GXV_SWITCH: draw with t->way from now on; GXV_PROBE: probe now; GXV_RESULT: result[last] is new; GXV_END. */
static inline int gxv_step(GxvTest* t, unsigned count, int have, int content, const uint8_t* sig, int stuck)
{
    if (t->state == GXV_DONE) return GXV_NOTHING;
    if (t->state == GXV_IDLE) {
        if (count < GXV_FIRST) return GXV_NOTHING;
        t->state = GXV_REF; t->way = GXV_CPU; t->from = count;
        return GXV_SWITCH;
    }
    const unsigned at = t->from + GXV_SETTLE;
    if (stuck) {                      /* nothing can be drawn any more: no further test */
        int r = GXV_SWITCH | GXV_END;
        if (t->state == GXV_TRY) { t->last = t->way; t->result[t->way] = GXV_R_HANG; t->diff[t->way] = t->dmax[t->way] = t->content[t->way] = -1; r |= GXV_RESULT; }
        t->way = GXV_CPU; t->state = GXV_DONE;
        return r;
    }
    if (count < at) return GXV_NOTHING;
    if (count == at) return GXV_PROBE;
    const int late = count >= at + GXV_LATE || count >= GXV_LAST;
    if (!have && !late) return GXV_NOTHING;
    if (t->state == GXV_REF) {
        t->ref_content = have ? content : -1;
        t->ref_ok = have && content > 64;
        if (!t->ref_ok) { t->way = GXV_CPU; t->state = GXV_DONE; return GXV_SWITCH | GXV_END; }   /* nothing to compare with */
        memcpy(t->ref, sig, GXV_SIG);
        return gxv_next(t, 0, count);
    }
    const int k = t->way;
    t->last = k;
    if (!have) { t->result[k] = GXV_R_NO_PROBE; t->diff[k] = t->dmax[k] = t->content[k] = -1; return GXV_RESULT | gxv_next(t, k + 1, count); }
    t->content[k] = content;
    t->diff[k] = gxv_diff(sig, t->ref, &t->dmax[k]);
    if (t->diff[k] < 2.5 && t->dmax[k] < 48) {          /* white against the picture in run 6 / 7: 7.8 / 103 */
        t->result[k] = GXV_R_OK; t->state = GXV_DONE;
        return GXV_RESULT | GXV_END;
    }
    t->result[k] = GXV_R_NOT_DRAWN;
    return GXV_RESULT | gxv_next(t, k + 1, count);
}

/* The last run's log: which ways to leave out. Only lines at a line start, only after "GXTEST id <id>" with this id. */
static inline void gxv_parse(const char* s, size_t n, const char* id, int skip[GXV_N])
{
    int mine = 0, open = -1;
    const size_t idn = strlen(id);
    for (int k = 0; k < GXV_N; k++) skip[k] = 0;
    for (size_t i = 0; i < n; ) {
        size_t e = i;
        while (e < n && s[e] != '\n') e++;
        size_t len = e - i;
        const char* p = s + i;
        if (len && p[len - 1] == '\r') len--;
        i = e + 1;
        if (len < 8 || memcmp(p, "GXTEST ", 7)) continue;
        p += 7; len -= 7;
        if (len > 3 && !memcmp(p, "id ", 3)) {
            mine = len - 3 == idn && !memcmp(p + 3, id, idn);
            open = -1;
            for (int k = 0; k < GXV_N; k++) skip[k] = 0;
            continue;
        }
        if (!mine) continue;
        if (len == 4 && !memcmp(p, "quit", 4)) { open = -1; continue; }
        for (int k = 0; k < GXV_N; k++) {
            const size_t w = strlen(gxv_ways[k].id);
            if (len <= w + 1 || memcmp(p + len - w, gxv_ways[k].id, w) || p[len - w - 1] != ' ') continue;
            const size_t v = len - w - 1;
            if (v == 3 && !memcmp(p, "try", 3)) open = k;
            else if (v == 4 && !memcmp(p, "hang", 4)) { skip[k] = 1; if (open == k) open = -1; }
            else if ((v == 2 && !memcmp(p, "ok", 2)) || (v == 2 && !memcmp(p, "no", 2))) { if (open == k) open = -1; }
        }
    }
    if (open >= 0) skip[open] = 1;
}
#endif
