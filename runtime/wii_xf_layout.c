/* wii_xf_layout.c - see wii_xf_layout.h */
#include "wii_xf_layout.h"
#include "wii_xf_fold.h"
#include <string.h>

const char* const wii_xf_layout_names[WII_XF_LAYOUTS] = {
    "fixed attributes", "(removed: stride 0 froze the 2DS) as L2", "fixed inputs per vertex", "one interleaved buffer"};

static unsigned comp_size(unsigned fmt) { return fmt == WII_GX_XF_FLOAT ? 4 : fmt == WII_GX_XF_SHORT ? 2 : 1; }

/* The component count the PICA is told: the array's stride filled up exactly (short3 in 8 bytes = short4, byte3 in 4 =
 * byte4). The extra components are the array's padding; the shader does not use them (position w and the scale of
 * missing source components are set by the uniforms). A stride of more than 4 components cannot be described: cnt as is
 * (wii_gx.c makes none; wii_xf_layout_hw_bad reports it). */
static unsigned value_size(const WiiGxXfInput* in) { return in->size ? in->size : in->stride; }
static uint8_t hw_cnt(const WiiGxXfInput* in)
{
    const unsigned n = value_size(in) / comp_size(in->fmt);
    return n >= in->cnt && n <= 4 ? (uint8_t)n : in->cnt;
}

int wii_xf_layout_hw_bad(const WiiXfLayout* l)
{
    for (int b = 0; b < l->nbuf; b++) {
        const WiiXfBuf* B = &l->buf[b];
        unsigned off = 0, big = 1;
        if (!B->n) return 1;
        for (unsigned j = 0; j < B->n; j++) {
            const unsigned k = B->attr[j], cs = comp_size(l->fmt[k]);
            if (!l->cnt[k] || l->cnt[k] > 4) return 1;
            off = (off + cs - 1) / cs * cs + cs * l->cnt[k];
            if (cs > big) big = cs;
        }
        if (!B->stride || B->stride != off || B->stride > 255 || B->stride % big || ((uintptr_t)B->p % big)) return 1;
    }
    return l->nbuf == 0;                      /* only fixed attributes: nothing to fetch */
}

/* L0: attribute k of the layout reads input in: behind the one before it in the same buffer if it lies there. *end: where that buffer's
 * attributes end so far (offset in data), *nb: buffers */
static void add_array(WiiXfLayout* l, const WiiGxXfInput* in, const uint8_t* data, int k, int* nb, uint32_t* end)
{
    const unsigned size = value_size(in);
    WiiXfBuf* b = *nb ? &l->buf[*nb - 1] : NULL;
    if (b && b->stride == in->stride && *end == in->off && size != in->stride) { b->attr[b->n++] = (uint8_t)k; *end += size; }
    else {
        if (b && (uint32_t)(b->p - data) + b->stride != *end) l->bad = 1;      /* the one before is complete: is it full? */
        b = &l->buf[(*nb)++];
        b->p = data + in->off; b->stride = in->stride; b->n = 1; b->attr[0] = (uint8_t)k;
        *end = in->off + size;
    }
}
static void end_arrays(WiiXfLayout* l, const uint8_t* data, int nb, uint32_t end)
{
    if (nb && (uint32_t)(l->buf[nb - 1].p - data) + l->buf[nb - 1].stride != end) l->bad = 1;
    l->nbuf = nb;
}

/* a fixed value as ubyte4 if every component is an integer 0..255 */
static int fixed_bytes(const float f[4])
{
    for (int c = 0; c < 4; c++) if (!(f[c] >= 0.0f && f[c] <= 255.0f) || f[c] != (float)(int)f[c]) return 0;
    return 1;
}

/* L3: bytes per vertex and whether input i goes as float4 (else ubyte4) */
static int l3_float(const WiiGxXf* x, int i)
{
    const WiiGxXfInput* in = &x->in[i];
    if (!in->cnt) return !fixed_bytes(in->fixed);
    return in->fmt != WII_GX_XF_UBYTE;          /* BYTE / SHORT / FLOAT arrays as float4, UBYTE arrays as ubyte4 */
}
static unsigned l3_stride(const WiiGxXf* x)
{
    unsigned s = 0;
    for (int i = 0; i < WII_GX_XF_INPUTS; i++) s += l3_float(x, i) ? 16 : 4;
    return s;
}

/* L2 repeats the fixed values beside arrays of their own: with the values of a vertex together it is L3 */
static int l_of(const WiiGxXf* x, int layout)
{
    if (layout == 1 || layout == 2) for (int i = 0; i < WII_GX_XF_INPUTS; i++) if (x->in[i].cnt && value_size(&x->in[i]) != x->in[i].stride) return 3;
    return layout;
}

unsigned wii_xf_layout_bytes(const WiiGxXf* x, unsigned nv, int layout)
{
    unsigned b = 0;
    layout = l_of(x, layout);
    switch (layout) {
    case 1: case 2:
        for (int i = 0; i < WII_GX_XF_INPUTS; i++)
            if (!x->in[i].cnt) b += ((fixed_bytes(x->in[i].fixed) ? 4u : 16u) * nv + 15u) & ~15u;
        break;
    case 3: b = l3_stride(x) * nv; break;
    default: break;
    }
    return b;
}

static void put_f32(uint8_t* p, float f) { memcpy(p, &f, 4); }   /* little-endian host = the PICA's byte order */

/* one attribute as the PICA loads it (little-endian; wii_pica_vsh.c pica_load_attr does the same for the host model) */
static void load_attr(const uint8_t* p, unsigned fmt, unsigned cnt, const float fill[4], float v[4])
{
    for (int c = 0; c < 4; c++) v[c] = fill[c];
    for (unsigned c = 0; c < cnt && c < 4; c++) {
        switch (fmt) {
        case WII_GX_XF_BYTE: v[c] = (float)(int8_t)p[c]; break;
        case WII_GX_XF_UBYTE: v[c] = (float)p[c]; break;
        case WII_GX_XF_SHORT: v[c] = (float)(int16_t)(p[2 * c] | p[2 * c + 1] << 8); break;
        default: { uint32_t u = (uint32_t)p[4 * c] | (uint32_t)p[4 * c + 1] << 8 | (uint32_t)p[4 * c + 2] << 16 | (uint32_t)p[4 * c + 3] << 24;
                   float f; memcpy(&f, &u, 4); v[c] = f; break; }
        }
    }
}
static const float k_fill[4] = {0.0f, 0.0f, 0.0f, 1.0f};

/* an input's array value (components < cnt; the rest 0, 0, 0, 1) */
static void array_value(const WiiGxXfInput* in, const uint8_t* data, unsigned v, float f[4])
{
    load_attr(data + in->off + (size_t)v * in->stride, in->fmt, in->cnt, k_fill, f);
}

void wii_xf_layout_build(const WiiGxXf* x, const uint8_t* data, unsigned nv, int layout, uint8_t* out, WiiXfLayout* l)
{
    if (layout == 0) {                            /* the usual one, for every draw: only the fields in use */
        int nb = 0;
        uint32_t end = 0;
        l->bad = 0;
        for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
            const WiiGxXfInput* in = &x->in[i];
            l->reg[i] = (uint8_t)i; l->cnt[i] = in->cnt ? hw_cnt(in) : 0;
            if (in->cnt) { l->fmt[i] = in->fmt; add_array(l, in, data, i, &nb, &end); }
            else { l->fmt[i] = 0; memcpy(l->fixed[i], in->fixed, sizeof l->fixed[i]); }
        }
        l->nattr = WII_GX_XF_INPUTS;
        end_arrays(l, data, nb, end);
        return;
    }
    memset(l, 0, sizeof *l);
    layout = l_of(x, layout);
    l->nattr = WII_GX_XF_INPUTS;
    if (layout == 3) {                            /* one buffer: float4 inputs first, then ubyte4 */
        int k = 0;
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < WII_GX_XF_INPUTS; i++)
                if (l3_float(x, i) == !pass) { l->reg[k] = (uint8_t)i; l->fmt[k] = pass ? WII_GX_XF_UBYTE : WII_GX_XF_FLOAT; l->cnt[k] = 4; k++; }
        const unsigned stride = l3_stride(x);
        for (unsigned v = 0; v < nv; v++) {
            uint8_t* p = out + (size_t)v * stride;
            for (int a = 0; a < WII_GX_XF_INPUTS; a++) {
                const WiiGxXfInput* in = &x->in[l->reg[a]];
                float f[4];
                if (in->cnt) array_value(in, data, v, f); else memcpy(f, in->fixed, sizeof f);
                if (l->fmt[a] == WII_GX_XF_FLOAT) { for (int c = 0; c < 4; c++) put_f32(p + 4 * c, f[c]); p += 16; }
                else { for (int c = 0; c < 4; c++) p[c] = (uint8_t)f[c]; p += 4; }
            }
        }
        l->nbuf = 1;
        l->buf[0].p = out; l->buf[0].stride = stride; l->buf[0].n = WII_GX_XF_INPUTS;
        for (int a = 0; a < WII_GX_XF_INPUTS; a++) l->buf[0].attr[a] = (uint8_t)a;
        return;
    }
    unsigned at = 0;
    for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
        const WiiGxXfInput* in = &x->in[i];
        l->reg[i] = (uint8_t)i;
        WiiXfBuf* b = &l->buf[l->nbuf];
        if (in->cnt) {                            /* an array: as given */
            l->fmt[i] = in->fmt; l->cnt[i] = hw_cnt(in);
            b->p = data + in->off; b->stride = in->stride; b->n = 1; b->attr[0] = (uint8_t)i; l->nbuf++;
            continue;
        }
        uint8_t* p = out + at;
        if (!fixed_bytes(in->fixed)) {
            l->fmt[i] = WII_GX_XF_FLOAT; l->cnt[i] = 4;
            for (unsigned v = 0; v < nv; v++) for (int c = 0; c < 4; c++) put_f32(p + 16 * v + 4 * c, in->fixed[c]);
            b->stride = 16;
            at += (16 * nv + 15u) & ~15u;
        } else {
            l->fmt[i] = WII_GX_XF_UBYTE; l->cnt[i] = 4;
            for (unsigned v = 0; v < nv; v++) for (int c = 0; c < 4; c++) p[4 * v + c] = (uint8_t)in->fixed[c];
            b->stride = 4;
            at += (4 * nv + 15u) & ~15u;
        }
        b->p = p; b->n = 1; b->attr[0] = (uint8_t)i; l->nbuf++;
    }
}

void wii_xf_layout_fold(const WiiGxXf* x, const uint8_t* data, int kind, unsigned norm, WiiXfLayout* l)
{
    int na = 0, nb = 0, have = 0;
    uint32_t end = 0;
    l->bad = 0;
    for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
        const WiiGxXfInput* in = &x->in[i];
        int reg = i;
        if (i == WII_GX_XF_IDX && kind != WII_XF_SKIN) continue;
        if (i >= WII_GX_XF_SRC0 && i < WII_GX_XF_SRC0 + WII_PICA_TEXUNITS && norm >> (i - WII_GX_XF_SRC0) & 1) {
            if (!have) reg = WII_XF_IN_NRM;
            else if (!in->cnt || value_size(in) == in->stride) continue;      /* the same normals again */
            else reg = WII_XF_IN_NONE + i;        /* they lie between the others: read, into an input the shader does not have */
            have = 1;
        }
        l->reg[na] = (uint8_t)reg; l->cnt[na] = in->cnt ? hw_cnt(in) : 0;
        if (in->cnt) { l->fmt[na] = in->fmt; add_array(l, in, data, na, &nb, &end); }
        else { l->fmt[na] = 0; memcpy(l->fixed[na], in->fixed, sizeof l->fixed[na]); }
        na++;
    }
    for (int i = na; i < WII_GX_XF_INPUTS; i++) l->reg[i] = l->fmt[i] = l->cnt[i] = 0;
    l->nattr = na;
    end_arrays(l, data, nb, end);
}

void wii_xf_layout_load(const WiiXfLayout* l, unsigned v, const float fill[4], float in[][4])
{
    for (int k = 0; k < l->nattr; k++)
        if (!l->cnt[k]) memcpy(in[l->reg[k]], l->fixed[k], sizeof in[0]);
    for (int b = 0; b < l->nbuf; b++) {
        const WiiXfBuf* B = &l->buf[b];
        unsigned off = 0;
        for (unsigned j = 0; j < B->n; j++) {
            const unsigned k = B->attr[j], cs = comp_size(l->fmt[k]);
            off = (off + cs - 1) / cs * cs;
            load_attr(B->p + (size_t)v * B->stride + off, l->fmt[k], l->cnt[k], fill ? fill : k_fill, in[l->reg[k]]);
            off += cs * l->cnt[k];
        }
    }
}
