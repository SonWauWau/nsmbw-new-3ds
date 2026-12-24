/* gx_res.h - how many pixels wide the picture is drawn: 512 where the GPU has the time, 320 where it has not (2026-12-23, wauwau asked
 * for more resolution). Pure, host test: test_gx_res.c.
 *
 * The Wii's picture is 640 pixels wide; on the top screen it is 320 of 400 columns, 640 of 800 in the wide mode the New 2DS XL has.
 * Up to CIA 38 it was drawn 512 x 512 (map: 46 ms a frame), since CIA 39 320 x 264. In CIA 40's run the levels took the GPU 9 - 14 of
 * the 16.7 ms a picture may take, the opened map 16 - 21: one fixed number is wrong for one of them.
 *
 * Fed with the time the GPU worked for each finished picture and the level it was drawn at. Up when for a while every picture would
 * have fitted at the higher level too, down after a few that did not. What the higher level costs is not known before it was tried:
 * it is learned from both sides of a change, and a try that failed makes the next one wait longer. */
#ifndef GX_RES_H
#define GX_RES_H
#define GXR_LEVELS 2
#define GXR_HOT 14.5f                     /* ms: more than that too often at the higher level: down */
#define GXR_COOL 13.0f                    /* ms: as long as the higher level would stay below: up */
#define GXR_WAIT 60u                      /* cool pictures it takes to go up (a hot one takes 30 away) */
#define GXR_WAIT_MAX 1920u
typedef struct GxRes {
    int level;                            /* the one the next picture is drawn at */
    float cost;                           /* a picture at level 1 takes this many times one at level 0 */
    float avg, before;                    /* ms: at this level; at the other one just before the change (0: not known) */
    unsigned stay, hot, cool, wait;       /* pictures at this level / hot ones / cool ones / needed to go up */
    unsigned ups, downs;
} GxRes;
static inline int gxr_width(int level) { return level > 0 ? 512 : 320; }
static inline void gxr_init(GxRes* r) { const GxRes z = {0, 1.2f, 0, 0, 0, 0, 0, GXR_WAIT, 0, 0}; *r = z; }
static inline void gxr_learn(GxRes* r, float ratio)
{
    ratio = ratio < 1.05f ? 1.05f : ratio > 1.6f ? 1.6f : ratio;       /* 1.6: every bit of it goes into pixels */
    r->cost = 0.5f * (r->cost + ratio);
}
static inline void gxr_change(GxRes* r, int level)
{
    r->before = r->avg; r->level = level; r->stay = r->hot = r->cool = 0; r->avg = 0;
}
/* a picture is finished: ms the GPU worked for it, the level it was drawn at. Returns the level for the next one */
static inline int gxr_picture(GxRes* r, float ms, int level)
{
    if (level != r->level || !(ms > 0) || ms > 1000) return r->level;     /* (drawn before the last change) */
    r->avg = r->stay++ ? r->avg + (ms - r->avg) / 16 : ms;
    if (r->level) {
        if (r->stay == 48 && r->before > 0) { gxr_learn(r, r->avg / r->before); r->before = 0; }
        if (ms > GXR_HOT) r->hot += 2; else if (r->hot) r->hot--;
        if (r->hot < 12) { if (r->stay == 600) r->wait = GXR_WAIT; return r->level; }
        if (r->before > 0) gxr_learn(r, r->avg / r->before);
        r->wait = r->stay < 600 ? (2 * r->wait < GXR_WAIT_MAX ? 2 * r->wait : GXR_WAIT_MAX) : GXR_WAIT;
        gxr_change(r, 0); r->downs++;
    } else {
        if (r->stay % 600 == 0) r->cost = r->cost > 1.15f ? r->cost - 0.05f : 1.1f;        /* another scene may need fewer pixels: try again some time */
        r->cool = ms * r->cost < GXR_COOL ? r->cool + 1 : r->cool > 30 ? r->cool - 30 : 0;
        if (r->cool >= r->wait) { gxr_change(r, 1); r->ups++; }
    }
    return r->level;
}
#endif
