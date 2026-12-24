/* wii_gx_batch.c - see wii_gx_batch.h */
#include "wii_gx_batch.h"
#include <string.h>

void wii_gx_batch_init(WiiGxBatch* b, WiiPicaVtx* vbo, unsigned vbo_cap, unsigned reserve, uint16_t* ibo,
                       unsigned ibo_cap, const WiiGxBatchOps* ops, void* user)
{
    memset(b, 0, sizeof *b);
    b->vbo = vbo; b->vbo_cap = vbo_cap; b->reserve = reserve < vbo_cap ? reserve : vbo_cap;
    b->ibo = ibo; b->ibo_cap = ibo_cap;
    b->ops = ops; b->user = user;
}

static void note_peaks(WiiGxBatch* b)
{
    if (b->vbo_used > b->peak_v) b->peak_v = b->vbo_used;
    if (b->ibo_used > b->peak_i) b->peak_i = b->ibo_used;
}

void wii_gx_batch_begin(WiiGxBatch* b)
{
    b->vbo_used = b->ibo_used = 0;
    b->pend_n = 0;
    b->base = 0;
    b->ops->set_base(b->user, b->vbo);
}

void wii_gx_batch_flush(WiiGxBatch* b)
{
    if (!b->pend_n) return;
    b->ops->draw_elements(b->user, b->ibo + b->pend_first, b->pend_n);
    b->pend_n = 0;
    b->runs++;
}

static void rebase(WiiGxBatch* b)          /* the pending run is flushed */
{
    b->base = b->vbo_used;
    b->ops->set_base(b->user, b->vbo + b->base);
    b->rebases++;
}

int wii_gx_batch_draw(WiiGxBatch* b, const WiiPicaState* st, const WiiPicaVtx* v, unsigned nv, const uint16_t* idx,
                      unsigned ni, int merge)
{
    if (nv == 0 || ni == 0) return 1;
    const unsigned limit = b->vbo_cap - b->reserve;   /* quads may already be in the reserve: vbo_used > limit */
    if (nv > WII_GX_BATCH_BASE_SPAN || b->vbo_used > limit || nv > limit - b->vbo_used) { b->dropped_vbo++; return 0; }
    const int need_rebase = b->vbo_used - b->base + nv > WII_GX_BATCH_BASE_SPAN;
    const int join = merge && b->pend_n && !need_rebase && b->ibo_used == b->pend_first + b->pend_n &&
                     !memcmp(&b->pend_st, st, sizeof *st);
    const unsigned start = join ? b->ibo_used : (b->ibo_used + WII_GX_BATCH_IDX_ALIGN - 1) / WII_GX_BATCH_IDX_ALIGN * WII_GX_BATCH_IDX_ALIGN;
    if (start > b->ibo_cap || ni > b->ibo_cap - start) { b->dropped_ibo++; return 0; }
    if (!join) {
        wii_gx_batch_flush(b);
        if (need_rebase) rebase(b);
        b->ops->apply(b->user, st);
        b->pend_st = *st;
        b->pend_first = start;
        b->ibo_used = start;
    }
    memcpy(b->vbo + b->vbo_used, v, (size_t)nv * sizeof *v);
    const unsigned off = b->vbo_used - b->base;  /* off + nv <= 65536, every idx < nv */
    uint16_t* o = b->ibo + b->ibo_used;
    for (unsigned i = 0; i < ni; i++) o[i] = (uint16_t)(idx[i] + off);
    b->vbo_used += nv;
    b->ibo_used += ni;
    b->pend_n += ni;
    b->draws++;
    note_peaks(b);
    return 1;
}

int wii_gx_batch_quad(WiiGxBatch* b, const WiiPicaVtx q[4])
{
    wii_gx_batch_flush(b);
    if (b->vbo_cap - b->vbo_used < 4) { b->dropped_quads++; return 0; }
    if (b->vbo_used - b->base + 4 > WII_GX_BATCH_BASE_SPAN) rebase(b);
    memcpy(b->vbo + b->vbo_used, q, 4 * sizeof *q);
    b->ops->draw_quad(b->user, b->vbo_used - b->base);
    b->vbo_used += 4;
    b->quads++;
    note_peaks(b);
    return 1;
}

uint8_t* wii_gx_batch_raw(WiiGxBatch* b, unsigned bytes, unsigned n, uint16_t** idx)
{
    wii_gx_batch_flush(b);
    const unsigned limit = b->vbo_cap - b->reserve;
    const uintptr_t at = (uintptr_t)(b->vbo + b->vbo_used), start = (at + 15u) & ~(uintptr_t)15u;
    const uint64_t need = ((uint64_t)(start - at) + bytes + sizeof(WiiPicaVtx) - 1) / sizeof(WiiPicaVtx);   /* slots */
    if (b->vbo_used > limit || need > limit - b->vbo_used) { b->dropped_vbo++; return NULL; }
    const unsigned first = (b->ibo_used + WII_GX_BATCH_IDX_ALIGN - 1) / WII_GX_BATCH_IDX_ALIGN * WII_GX_BATCH_IDX_ALIGN;
    if (first > b->ibo_cap || n > b->ibo_cap - first) { b->dropped_ibo++; return NULL; }
    b->vbo_used += (unsigned)need;
    b->ibo_used = first + n;
    *idx = b->ibo + first;
    b->raws++;
    note_peaks(b);
    return (uint8_t*)start;
}
