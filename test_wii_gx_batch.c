/*
 * test_wii_gx_batch.c - wii_gx_batch.c (gx_citro.c's vertex / index placement) against a model of what the PICA
 * draws: at the end of each frame every recorded GPU call is resolved the way the GPU reads it then (index i of a
 * draw_elements = vertex base + i of the VBO memory, quads = 4 vertices at base + first) and the result must be
 * exactly the triangles of the accepted draws (draw's vertices through its own indices) and the quads, in order,
 * each draw with its own state.
 * Also: a draw is dropped only when it does not fit (vertices: vbo_cap - reserve; indices: ibo_cap after the run
 * alignment), a quad only when the whole VBO is full; no vertex outside the frame's written part is referenced;
 * runs start 16-byte aligned; consecutive draws with one state and merge on are one GPU draw unless a rebase or a
 * quad came between; the VBO / index buffer never overflow (guard words after both).
 * Random scenarios (fixed seeds), small capacities so drops and rebases happen.
 */
#include "wii_gx_batch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { if (g_fail < 12) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } g_fail++; } } while (0)

static uint32_t g_rng;
static uint32_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 17; g_rng ^= g_rng << 5; return g_rng; }
static unsigned rr(unsigned lo, unsigned hi) { return lo + rnd() % (hi - lo + 1); }   /* [lo, hi] */

/* ---- mock GPU: records the calls, resolves them at the end of the frame */
typedef struct { int kind; unsigned base; size_t ioff; unsigned n; int state; } Call;   /* kind 0 elements, 1 quad */
static struct {
    WiiGxBatch* b;
    unsigned base;                       /* vertex index the GPU base points at */
    int state, state_set;                /* last apply: index into g_states */
    Call* calls; size_t ncalls, cap;
    unsigned set_base_calls;
} M;
static WiiPicaState g_states[4];
static int state_id(const WiiPicaState* s) { for (int i = 0; i < 4; i++) if (!memcmp(&g_states[i], s, sizeof *s)) return i; return -1; }

static void push(Call c)
{
    if (M.ncalls == M.cap) { M.cap = M.cap ? 2 * M.cap : 256; M.calls = realloc(M.calls, M.cap * sizeof *M.calls); }
    M.calls[M.ncalls++] = c;
}
static void op_set_base(void* u, const WiiPicaVtx* base)
{
    (void)u;
    CHECK(base >= M.b->vbo && base <= M.b->vbo + M.b->vbo_cap, "set_base outside the VBO");
    M.base = (unsigned)(base - M.b->vbo);
    M.set_base_calls++;
}
static void op_apply(void* u, const WiiPicaState* st) { (void)u; M.state = state_id(st); M.state_set = 1; CHECK(M.state >= 0, "apply: unknown state"); }
static void op_draw_elements(void* u, const uint16_t* idx, unsigned n)
{
    (void)u;
    CHECK(M.state_set, "draw_elements before any apply");
    CHECK(idx >= M.b->ibo && idx + n <= M.b->ibo + M.b->ibo_cap, "indices outside the index buffer");
    const size_t off = (size_t)(idx - M.b->ibo);
    CHECK(off % WII_GX_BATCH_IDX_ALIGN == 0, "run not 16-byte aligned (index %zu)", off);
    CHECK(n % 3 == 0 && n > 0, "draw_elements with %u indices", n);
    push((Call){0, M.base, off, n, M.state});
}
static void op_draw_quad(void* u, unsigned first) { (void)u; push((Call){1, M.base, first, 4, -1}); }
static const WiiGxBatchOps g_ops = { op_set_base, op_apply, op_draw_elements, op_draw_quad };

/* ---- expected stream: per event the vertices in GPU order (triangle corners / quad corners) */
typedef struct { int kind; int state; WiiPicaVtx* v; unsigned n; int new_run; } Ev;

static void make_vtx(WiiPicaVtx* v, uint32_t tag)   /* unique content per vertex */
{
    memset(v, 0, sizeof *v);
    v->pos[0] = (float)(tag & 0xFFFF); v->pos[1] = (float)(tag >> 16); v->pos[2] = (float)(rnd() & 0xFFF); v->pos[3] = 1.0f;
    memcpy(v->col, &tag, 4);
    v->tc[0][0] = (float)(rnd() & 0xFFFF);
}

static unsigned g_drops_vbo, g_drops_ibo, g_drops_quad, g_rebases, g_runs, g_draws, g_frames, g_raws, g_drops_raw;
typedef struct { uint8_t* p; unsigned bytes; uint16_t* idx; unsigned n; uint32_t tag; } Raw;

static void scenario(uint32_t seed)
{
    g_rng = seed * 2654435761u + 1;
    const unsigned vbo_cap = rnd() % 3 ? rr(64, 4000) : rr(66000, 200000);
    const unsigned reserve = rr(0, 3) ? rr(4, 64) : 0;
    const unsigned ibo_cap = rr(48, rnd() % 2 ? 6000 : 400000);
    const unsigned GUARD = 64;
    WiiPicaVtx* vbo = malloc((vbo_cap + GUARD) * sizeof *vbo);
    uint16_t* ibo = malloc((ibo_cap + GUARD) * sizeof *ibo);
    memset(vbo + vbo_cap, 0xA5, GUARD * sizeof *vbo);
    memset(ibo + ibo_cap, 0xA5, GUARD * sizeof *ibo);
    WiiGxBatch b;
    wii_gx_batch_init(&b, vbo, vbo_cap, reserve, ibo, ibo_cap, &g_ops, NULL);
    memset(&M, 0, sizeof M);
    M.b = &b;
    for (int i = 0; i < 4; i++) { memset(&g_states[i], 0, sizeof g_states[i]); g_states[i].nstages = 1 + i; g_states[i].blend_src = (uint8_t)rnd(); }
    const unsigned nframes = rr(1, 4);
    uint32_t tag = seed << 20;
    for (unsigned f = 0; f < nframes; f++) {
        M.ncalls = 0;
        M.state_set = 0;
        wii_gx_batch_begin(&b);
        CHECK(M.base == 0, "frame begin: base not the VBO start");
        Ev* ev = NULL; size_t nev = 0, evcap = 0;
        Raw* raws = NULL; size_t nraw = 0, rawcap = 0;
        const unsigned nevents = rr(1, 400);
        int force_new = 1, prev_sid = -1;     /* the next accepted draw must start a GPU run */
        unsigned f_hi_v = 0, f_hi_i = 0;      /* largest vbo_used / ibo_used seen this frame */
        for (unsigned e = 0; e < nevents; e++) {
            const unsigned sb_before = M.set_base_calls, base_before = M.base;
            const unsigned used_v = b.vbo_used, used_i = b.ibo_used;
            /* gx_citro.c frame_end flushes only [0, vbo_used) / [0, ibo_used) of the frame (hardware run 6): the
               counters must never shrink inside a frame */
            CHECK(used_v >= f_hi_v && used_i >= f_hi_i, "used counters shrank inside a frame (%u < %u or %u < %u)", used_v, f_hi_v, used_i, f_hi_i);
            f_hi_v = used_v; f_hi_i = used_i;
            if (rnd() % 16 == 0) {            /* raw room for a GPU-transform draw (wii_gx_batch_raw) */
                const unsigned bytes = rnd() % 4 ? rr(1, 3000) : rr(3000, 400000), n = rr(1, rnd() % 2 ? 600 : 30000);
                uint16_t* ri = NULL;
                uint8_t* rp = wii_gx_batch_raw(&b, bytes, n, &ri);
                force_new = 1;                /* the pending run was sent */
                const uintptr_t at = (uintptr_t)(vbo + used_v), st = (at + 15) & ~(uintptr_t)15;
                const unsigned long long slots = (st - at + bytes + sizeof(WiiPicaVtx) - 1) / sizeof(WiiPicaVtx);
                const unsigned astart = (used_i + WII_GX_BATCH_IDX_ALIGN - 1) / WII_GX_BATCH_IDX_ALIGN * WII_GX_BATCH_IDX_ALIGN;
                const int fits = used_v <= vbo_cap - reserve && slots <= (unsigned long long)vbo_cap - reserve - used_v &&
                                 (unsigned long long)astart + n <= ibo_cap;
                CHECK(!!rp == fits, "raw %u bytes %u indices: got %p, fits %d (%u/%u-%u used, idx %u/%u)", bytes, n, (void*)rp, fits,
                      used_v, vbo_cap, reserve, used_i, ibo_cap);
                CHECK(M.set_base_calls == sb_before, "raw moved the base");
                if (!rp) { CHECK(b.vbo_used == used_v && b.ibo_used == used_i, "a failed raw used room"); g_drops_raw++; continue; }
                CHECK(((uintptr_t)rp & 15) == 0 && (uintptr_t)rp >= at && rp + bytes <= (uint8_t*)(vbo + b.vbo_used) &&
                      b.vbo_used <= vbo_cap - reserve, "raw vertex room misplaced");
                CHECK(ri >= ibo + used_i && (size_t)(ri - ibo) % WII_GX_BATCH_IDX_ALIGN == 0 && ri + n <= ibo + b.ibo_used &&
                      b.ibo_used <= ibo_cap, "raw index room misplaced");
                /* the caller's own data: must survive the rest of the frame untouched */
                for (unsigned k = 0; k < bytes; k++) rp[k] = (uint8_t)(tag * 31u + k);
                for (unsigned k = 0; k < n; k++) ri[k] = (uint16_t)(tag * 7u + k);
                if (nraw == rawcap) { rawcap = rawcap ? 2 * rawcap : 16; raws = realloc(raws, rawcap * sizeof *raws); }
                raws[nraw++] = (Raw){rp, bytes, ri, n, tag};
                tag++;
                g_raws++;
                op_set_base(NULL, b.vbo + b.base);   /* gx_citro.c points the GPU back at the batch's base */
                continue;
            }
            if (rnd() % 20 == 0) {            /* a quad (copy / clear / present) */
                WiiPicaVtx q[4];
                for (int k = 0; k < 4; k++) make_vtx(&q[k], tag++);
                const int ok = wii_gx_batch_quad(&b, q);
                force_new = 1;                /* drawn or not, the pending run was sent */
                CHECK(ok == (vbo_cap - used_v >= 4), "quad: ok %d with %u of %u vertices used", ok, used_v, vbo_cap);
                if (M.set_base_calls != sb_before) CHECK(used_v - base_before + 4 > WII_GX_BATCH_BASE_SPAN, "quad rebased without need");
                if (!ok) { g_drops_quad++; continue; }
                CHECK(used_v + 4 - M.base <= WII_GX_BATCH_BASE_SPAN, "quad beyond base + 65535 (at %u, base %u)", used_v, M.base);
                if (nev == evcap) { evcap = evcap ? 2 * evcap : 64; ev = realloc(ev, evcap * sizeof *ev); }
                ev[nev].kind = 1; ev[nev].state = -1; ev[nev].n = 4; ev[nev].new_run = 0;
                ev[nev].v = malloc(4 * sizeof(WiiPicaVtx)); memcpy(ev[nev].v, q, sizeof q);
                nev++;
                continue;
            }
            unsigned nv;
            const unsigned r = rnd() % 100;
            if (r < 80) nv = rr(3, 64); else if (r < 97) nv = rr(65, 6000); else nv = rr(30000, 65535);
            const unsigned ntri = rnd() % 4 ? rr(1, nv) : rr(1, 3 * nv);
            WiiPicaVtx* v = malloc(nv * sizeof *v);
            uint16_t* idx = malloc(3 * ntri * sizeof *idx);
            for (unsigned k = 0; k < nv; k++) make_vtx(&v[k], tag++);
            for (unsigned k = 0; k < 3 * ntri; k++) idx[k] = (uint16_t)(rnd() % nv);
            const int sid = (int)(rnd() % 4 == 0 ? rnd() % 4 : (e / 7) % 4);
            const int merge = rnd() % 10 != 0;
            const int ok = wii_gx_batch_draw(&b, &g_states[sid], v, nv, idx, 3 * ntri, merge);
            /* fits? vertices below vbo_cap - reserve, indices after the run alignment (a joined run is not aligned
               again: when it does not fit aligned it may still fit joined, so only "aligned fits -> accepted" and
               "unaligned does not fit -> dropped" are certain) */
            const int vfit = (unsigned long long)used_v + nv <= (unsigned long long)vbo_cap - reserve;
            const unsigned astart = (used_i + WII_GX_BATCH_IDX_ALIGN - 1) / WII_GX_BATCH_IDX_ALIGN * WII_GX_BATCH_IDX_ALIGN;
            if (!vfit) CHECK(!ok, "draw of %u vertices accepted with %u used, cap %u reserve %u", nv, used_v, vbo_cap, reserve);
            if (vfit && (unsigned long long)astart + 3 * ntri <= ibo_cap) CHECK(ok, "draw that fits was dropped (%u+%u verts of %u-%u, idx %u+%u of %u)", used_v, nv, vbo_cap, reserve, used_i, 3 * ntri, ibo_cap);
            if ((unsigned long long)used_i + 3 * ntri > ibo_cap) CHECK(!ok, "draw accepted beyond the index buffer");
            const int rebased = M.set_base_calls != sb_before;
            if (!ok) { CHECK(!rebased, "a dropped draw moved the base"); if (!vfit) g_drops_vbo++; else g_drops_ibo++; free(v); free(idx); continue; }
            if (rebased) CHECK(used_v - base_before + nv > WII_GX_BATCH_BASE_SPAN, "draw rebased without need");
            CHECK(used_v + nv - M.base <= WII_GX_BATCH_BASE_SPAN, "draw vertices beyond base + 65535 (%u+%u, base %u)", used_v, nv, M.base);
            CHECK(b.vbo_used <= vbo_cap - reserve, "game vertices in the reserve");
            if (nev == evcap) { evcap = evcap ? 2 * evcap : 64; ev = realloc(ev, evcap * sizeof *ev); }
            ev[nev].kind = 0; ev[nev].state = sid; ev[nev].n = 3 * ntri;
            ev[nev].new_run = force_new || !merge || sid != prev_sid || rebased;
            force_new = 0; prev_sid = sid;
            ev[nev].v = malloc(3 * ntri * sizeof(WiiPicaVtx));
            for (unsigned k = 0; k < 3 * ntri; k++) ev[nev].v[k] = v[idx[k]];
            nev++;
            g_draws++;
            free(v); free(idx);
        }
        wii_gx_batch_flush(&b);
        CHECK(b.vbo_used <= vbo_cap && b.ibo_used <= ibo_cap, "buffers overflowed: %u/%u %u/%u", b.vbo_used, vbo_cap, b.ibo_used, ibo_cap);
        {
            int guard_ok = 1;
            const uint8_t* gv = (const uint8_t*)(vbo + vbo_cap); const uint8_t* gi = (const uint8_t*)(ibo + ibo_cap);
            for (size_t k = 0; k < GUARD * sizeof *vbo; k++) guard_ok &= gv[k] == 0xA5;
            for (size_t k = 0; k < GUARD * sizeof *ibo; k++) guard_ok &= gi[k] == 0xA5;
            CHECK(guard_ok, "write past the end of the VBO / index buffer");
        }
        for (size_t r = 0; r < nraw; r++) {  /* raw rooms untouched by later draws / quads / raws */
            int same = 1;
            for (unsigned k = 0; k < raws[r].bytes; k++) same &= raws[r].p[k] == (uint8_t)(raws[r].tag * 31u + k);
            for (unsigned k = 0; k < raws[r].n; k++) same &= raws[r].idx[k] == (uint16_t)(raws[r].tag * 7u + k);
            CHECK(same, "raw room %zu overwritten", r);
        }
        free(raws);
        {   /* every GPU read of the frame inside the flushed ranges [0, vbo_used) x WiiPicaVtx, [0, ibo_used) indices */
            int in = 1;
            for (size_t k = 0; k < M.ncalls; k++) {
                const Call* c = &M.calls[k];
                if (c->kind == 1) { in &= c->base + c->ioff + 4 <= b.vbo_used; continue; }
                in &= c->ioff + c->n <= b.ibo_used;
                for (unsigned j = 0; j < c->n && c->ioff + j < ibo_cap; j++) in &= c->base + b.ibo[c->ioff + j] < b.vbo_used;
            }
            CHECK(in, "a GPU read lies past vbo_used / ibo_used: gx_citro.c frame_end would not flush it");
        }
        /* resolve the GPU calls now (the GPU reads the buffers after the frame was built) and walk the events */
        size_t ei = 0, ek = 0;               /* event, vertex within it */
        for (size_t c = 0; c < M.ncalls && !g_fail; c++) {
            const Call* k = &M.calls[c];
            if (k->kind == 1) {
                CHECK(ek == 0 && ei < nev && ev[ei].kind == 1, "quad call where the events have no quad");
                if (g_fail) break;
                CHECK(k->base + k->ioff + 4 <= b.vbo_used, "quad outside the written vertices");
                CHECK(!memcmp(&vbo[k->base + k->ioff], ev[ei].v, 4 * sizeof(WiiPicaVtx)), "quad vertices differ");
                ei++;
                continue;
            }
            /* one GPU run: the triangles of one or more consecutive draws with this state; exactly the draws that
               had to start a run (first of the frame / after a quad, merge off, other state, rebase) start one */
            g_runs++;
            unsigned ndraws_in_run = 0;
            for (unsigned i = 0; i < k->n && !g_fail; i++) {
                const unsigned vi = k->base + ibo[k->ioff + i];
                CHECK(vi < b.vbo_used, "index %u -> vertex %u not written this frame (%u)", i, vi, b.vbo_used);
                CHECK(ei < nev && ev[ei].kind == 0, "GPU draws more triangles than were accepted");
                if (g_fail) break;
                if (ek == 0) {
                    ndraws_in_run++;
                    CHECK(ev[ei].state == k->state, "draw %zu drawn with state %d, wants %d", ei, k->state, ev[ei].state);
                    if (ndraws_in_run == 1) CHECK(ev[ei].new_run, "draw %zu starts a GPU run, it should have joined the last one", ei);
                    else CHECK(!ev[ei].new_run, "draw %zu joined a GPU run, it had to start one", ei);
                }
                CHECK(!memcmp(&vbo[vi], &ev[ei].v[ek], sizeof(WiiPicaVtx)), "draw %zu vertex %zu differs", ei, ek);
                if (++ek == ev[ei].n) { ek = 0; ei++; }
            }
            CHECK(ek == 0, "a GPU run ends inside a draw");
        }
        if (!g_fail) CHECK(ei == nev && ek == 0, "GPU drew %zu of %zu events", ei, nev);
        for (size_t i = 0; i < nev; i++) free(ev[i].v);
        free(ev);
        g_frames++;
    }
    g_rebases += (unsigned)b.rebases;
    free(vbo); free(ibo); free(M.calls);
}

/* Edge cases at the u16 limit: draws (or quads) that end exactly at base + 65536 must not rebase, one vertex more
 * must. Every index of each draw is used, the last vertex included. */
static void edges(void)
{
    const unsigned cap = 140000;
    WiiPicaVtx* vbo = calloc(cap, sizeof *vbo);
    uint16_t* ibo = calloc(400000, sizeof *ibo);
    WiiPicaVtx* v = malloc(65535 * sizeof *v);
    uint16_t* idx = malloc(3 * 65535 * sizeof *idx);
    static const struct { unsigned first, second; int quad; int want_rebase; } cases[] = {
        { 65533, 3, 0, 0 }, { 65534, 3, 0, 1 }, { 65532, 4, 1, 0 }, { 65533, 4, 1, 1 }, { 65535, 1, 0, 0 }, { 65535, 2, 0, 1 },
    };
    for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        WiiGxBatch b;
        wii_gx_batch_init(&b, vbo, cap, 8, ibo, 400000, &g_ops, NULL);
        memset(&M, 0, sizeof M); M.b = &b;
        memset(&g_states[0], 0, sizeof g_states[0]);
        wii_gx_batch_begin(&b);
        for (unsigned k = 0; k < cases[c].first; k++) make_vtx(&v[k], 0x100000u + k);
        for (unsigned k = 0; k < cases[c].first; k++) { idx[3 * k] = (uint16_t)k; idx[3 * k + 1] = (uint16_t)k; idx[3 * k + 2] = (uint16_t)k; }
        CHECK(wii_gx_batch_draw(&b, &g_states[0], v, cases[c].first, idx, 3 * cases[c].first, 1), "edge %u: first draw dropped", c);
        const unsigned sb = M.set_base_calls;
        WiiPicaVtx w[4];
        for (unsigned k = 0; k < 4; k++) make_vtx(&w[k], 0x200000u + k);
        const uint16_t widx[12] = { 0, 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3 };
        if (cases[c].quad) { wii_gx_batch_flush(&b); CHECK(wii_gx_batch_quad(&b, w), "edge %u: quad dropped", c); }
        else CHECK(wii_gx_batch_draw(&b, &g_states[0], w, cases[c].second, widx, 3 * cases[c].second, 1), "edge %u: second draw dropped", c);
        wii_gx_batch_flush(&b);
        CHECK((M.set_base_calls != sb) == cases[c].want_rebase, "edge %u (%u + %u%s): rebase %d, want %d", c, cases[c].first,
              cases[c].second, cases[c].quad ? " quad" : "", M.set_base_calls != sb, cases[c].want_rebase);
        /* the GPU reads the second draw's / quad's vertices where they are */
        const Call* k = &M.calls[M.ncalls - 1];
        if (cases[c].quad) CHECK(k->kind == 1 && !memcmp(&vbo[k->base + k->ioff], w, sizeof w), "edge %u: quad vertices", c);
        else {
            int ok = k->kind == 0;
            const unsigned n = 3 * cases[c].second;
            for (unsigned i = 0; ok && i < n; i++) ok = !memcmp(&vbo[k->base + ibo[k->ioff + k->n - n + i]], &w[i / 3], sizeof w[0]);
            CHECK(ok, "edge %u: second draw's vertices read wrong", c);
        }
        free(M.calls);
    }
    free(vbo); free(ibo); free(v); free(idx);
}

int main(int argc, char** argv)
{
    edges();
    const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 400;
    for (unsigned s = 1; s <= n && !g_fail; s++) scenario(s);
    printf("wii_gx_batch: %u scenarios, %u frames, %u draws accepted in %u GPU runs, %u rebases, dropped %u (vertices) "
           "%u (indices) %u quads; %u raw rooms (%u refused)\n", n, g_frames, g_draws, g_runs, g_rebases, g_drops_vbo, g_drops_ibo,
           g_drops_quad, g_raws, g_drops_raw);
    if (!g_raws || !g_drops_raw) { printf("FAIL: raw rooms not exercised both ways (test too weak)\n"); g_fail++; }
    if (!g_rebases) { printf("FAIL: no scenario rebased (test too weak)\n"); g_fail++; }
    if (!g_drops_vbo || !g_drops_ibo) { printf("FAIL: no drops of both kinds (test too weak)\n"); g_fail++; }
    if (g_runs >= g_draws) { printf("FAIL: nothing merged (test too weak)\n"); g_fail++; }
    if (g_fail) { printf("%d FAILED\n", g_fail); return 1; }
    printf("wii_gx_batch: all checks passed\n");
    return 0;
}
