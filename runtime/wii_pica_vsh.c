/* wii_pica_vsh.c - see wii_pica_vsh.h (host only) */
#include "wii_pica_vsh.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(char* err, size_t n, int code, const char* fmt, ...)
{
    if (err && n) { va_list ap; va_start(ap, fmt); vsnprintf(err, n, fmt, ap); va_end(ap); }
    return code;
}

static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
static float f32u(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

/* Azahar Float<16,7>::FromRaw */
float pica_f24_to_f32(uint32_t hex)
{
    hex &= 0xFFFFFF;
    int exponent = (int)((hex >> 16) & 0x7F);
    const uint32_t mantissa = hex & 0xFFFF, sign = (hex >> 23) & 1;
    uint32_t r;
    if (hex & 0x7FFFFF) {
        exponent = exponent == 0x7F ? 255 : exponent + 64;
        r = sign << 31 | (uint32_t)exponent << 23 | mantissa << 7;
    } else r = sign << 31;
    return f32u(r);
}

int pica_shbin_parse(PicaShbin* s, const uint8_t* d, size_t len, unsigned dvle, char* err, size_t errlen)
{
    memset(s, 0, sizeof *s);
    if (len < 12 || memcmp(d, "DVLB", 4)) return fail(err, errlen, -1, "not a SHBIN (no DVLB)");
    const uint32_t ndvle = rd32(d + 4);
    if (dvle >= ndvle || 8 + 4 * (size_t)ndvle + 24 > len) return fail(err, errlen, -2, "DVLE %u of %u", dvle, ndvle);
    const size_t p = 8 + 4 * (size_t)ndvle;                 /* DVLP */
    if (memcmp(d + p, "DVLP", 4)) return fail(err, errlen, -3, "no DVLP");
    const size_t code = p + rd32(d + p + 8), ncode = rd32(d + p + 12), op = p + rd32(d + p + 16), nop = rd32(d + p + 20);
    if (ncode > PICA_VSH_MAX_CODE || nop > PICA_VSH_MAX_OPDESC || code + 4 * ncode > len || op + 8 * nop > len)
        return fail(err, errlen, -4, "DVLP sizes (%zu words, %zu opdescs)", ncode, nop);
    for (size_t i = 0; i < ncode; i++) s->code[i] = rd32(d + code + 4 * i);
    for (size_t i = 0; i < nop; i++) s->opdesc[i] = rd32(d + op + 8 * i);
    s->ncode = (unsigned)ncode; s->nopdesc = (unsigned)nop;
    const size_t e = rd32(d + 8 + 4 * dvle);                /* DVLE */
    if (e + 64 > len || memcmp(d + e, "DVLE", 4)) return fail(err, errlen, -5, "no DVLE at %zu", e);
    if (((rd32(d + e + 4) >> 16) & 0xFF) != 0) return fail(err, errlen, -6, "not a vertex shader");
    s->main_off = rd32(d + e + 8); s->endmain_off = rd32(d + e + 12);
    const size_t ct = e + rd32(d + e + 24), nct = rd32(d + e + 28);
    const size_t ot = e + rd32(d + e + 40), nout = rd32(d + e + 44);
    const size_t ut = e + rd32(d + e + 48), nut = rd32(d + e + 52);
    const size_t sym = e + rd32(d + e + 56), nsym = rd32(d + e + 60);
    if (nct > PICA_VSH_MAX_CONST || nout > 16 || nut > PICA_VSH_MAX_UNIF || ct + 20 * nct > len || ot + 8 * nout > len ||
        ut + 8 * nut > len || sym + nsym > len)
        return fail(err, errlen, -7, "DVLE tables out of range");
    for (size_t i = 0; i < nct; i++) {
        const uint8_t* c = d + ct + 20 * i;
        s->cst[i].type = (uint8_t)rd16(c); s->cst[i].id = (uint8_t)rd16(c + 2);
        for (int k = 0; k < 4; k++) { s->cst[i].raw[k] = rd32(c + 4 + 4 * k); s->cst[i].f[k] = pica_f24_to_f32(s->cst[i].raw[k]); }
    }
    s->ncst = (unsigned)nct;
    for (size_t i = 0; i < nout; i++) {
        const uint8_t* o = d + ot + 8 * i;
        s->out[i].type = rd16(o); s->out[i].reg = rd16(o + 2); s->out[i].mask = o[4];
    }
    s->nout = (unsigned)nout;
    for (size_t i = 0; i < nut; i++) {
        const uint8_t* u = d + ut + 8 * i;
        const size_t so = rd32(u);
        if (so >= nsym) return fail(err, errlen, -8, "uniform symbol offset");
        const char* name = (const char*)(d + sym + so);
        size_t nl = 0;
        while (nl < nsym - so && name[nl]) nl++;                 /* strnlen (POSIX, not C11) */
        if (nl >= sizeof s->unif[i].name) return fail(err, errlen, -9, "uniform name too long");
        memcpy(s->unif[i].name, name, nl); s->unif[i].name[nl] = 0;
        s->unif[i].start = rd16(u + 4); s->unif[i].end = rd16(u + 6);
    }
    s->nunif = (unsigned)nut;
    if (s->main_off >= s->ncode) return fail(err, errlen, -10, "main offset %u", s->main_off);
    return 0;
}

int pica_shbin_load(PicaShbin* s, const char* path, unsigned dvle, char* err, size_t errlen)
{
    FILE* f = fopen(path, "rb");
    if (!f) return fail(err, errlen, -20, "cannot open %s", path);
    uint8_t buf[65536];
    const size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    return pica_shbin_parse(s, buf, n, dvle, err, errlen);
}

int pica_shbin_uniform(const PicaShbin* s, const char* name, int* index, int* count)
{
    for (unsigned i = 0; i < s->nunif; i++) {
        if (strcmp(s->unif[i].name, name)) continue;
        const int a = s->unif[i].start, b = s->unif[i].end;
        if (count) *count = b - a + 1;
        if (a >= 0x10 && a < 0x70) { if (index) *index = a - 0x10; return 'f'; }
        if (a >= 0x70 && a < 0x74) { if (index) *index = a - 0x70; return 'i'; }
        if (a >= 0x78 && a < 0x88) { if (index) *index = a - 0x78; return 'b'; }
        return 0;
    }
    return 0;
}

void pica_vsh_apply_consts(const PicaShbin* s, PicaVshUniforms* u)
{
    for (unsigned i = 0; i < s->ncst; i++) {
        const unsigned id = s->cst[i].id;
        if (s->cst[i].type == 0 && id < 16) { if (s->cst[i].raw[0] & 1) u->b |= (uint16_t)(1u << id); else u->b &= (uint16_t)~(1u << id); }
        else if (s->cst[i].type == 1 && id < 4) for (int k = 0; k < 4; k++) u->i[id][k] = (uint8_t)(s->cst[i].raw[0] >> (8 * k));
        else if (s->cst[i].type == 2 && id < 96) for (int k = 0; k < 4; k++) u->f[id][k] = s->cst[i].f[k];
    }
}

/* ---- interpreter ---- */
static inline float fmul(float a, float b)
{
    float r = a * b;
    if (isnan(r) && !isnan(a) && !isnan(b)) r = 0.0f;
    return r;
}

static inline unsigned bits(uint32_t v, unsigned lo, unsigned n) { return (v >> lo) & ((1u << n) - 1u); }

/* the real PICA's registers: float24 = 1 sign, 7 exponent (bias 63), 16 mantissa bits; how it rounds is not known */
int pica_vsh_f24;
float pica_f24_round(float f, int mode)
{
    if (!mode || !isfinite(f) || f == 0.0f) return f;
    uint32_t u; memcpy(&u, &f, 4);
    if (mode == 1) u += 0x40;                    /* to nearest (halves away from 0) */
    u &= ~0x7Fu;                                 /* mode 2: cut */
    const int e = (int)(u >> 23 & 0xFF) - 127;
    if (e < -62) u &= 0x80000000u;               /* too small: 0 */
    float r; memcpy(&r, &u, 4);
    return r;
}

typedef struct { unsigned final_addr, return_addr; unsigned repeat; int loop_inc; unsigned loop_addr; } CallEnt;

int pica_vsh_run(const PicaShbin* s, const PicaVshUniforms* u, const float in[16][4], float out[16][4],
                 PicaVshStats* st, char* err, size_t errlen)
{
    float tmp[16][4];
    memset(tmp, 0, sizeof tmp);
    static const float ones[4] = {1, 1, 1, 1};
    int areg[3] = {0, 0, 0};                     /* a0.x, a0.y, aL */
    int cc[2] = {0, 0};
    CallEnt stack[16]; int sp = 0;
    unsigned pc = s->main_off;
    uint64_t n = 0;
    uint8_t wr[16] = {0};                        /* output components written so far (bit 3 = x, as in the opdesc) */
    int mova_last = 0;                           /* the instruction before was a MOVA */
    if (st) st->runs++;
#define SRC(idx, off) ((idx) < 0x10 ? in[(idx)] : (idx) < 0x20 ? (const float*)tmp[(idx) - 0x10] : \
                       ((off) == 0 ? u->f[(idx) - 0x20] : ((((idx) - 0x20 + (off)) & 0x7F) < 96 ? u->f[(((idx) - 0x20 + (off)) & 0x7F)] : ones)))
    for (;;) {
        if (sp) {
            CallEnt* t = &stack[sp - 1];
            if (pc == t->final_addr) {
                areg[2] += t->loop_inc;
                if (t->repeat-- == 0) { pc = t->return_addr; sp--; }
                else pc = t->loop_addr;
                continue;
            }
        }
        if (pc >= s->ncode) return fail(err, errlen, -30, "pc %u past the code (%u words)", pc, s->ncode);
        if (++n > 100000) return fail(err, errlen, -31, "runaway program");
        const uint32_t w = s->code[pc];
        const unsigned opc = w >> 26;
        unsigned next = pc + 1;
        if (opc == 0x12 && mova_last) return fail(err, errlen, -37, "hardware rule: two MOVA in a row (the PICA freezes), at %u", pc);
        mova_last = opc == 0x12;
#define CALL(off, num, ret, rep, inc) do { if (sp == 16) return fail(err, errlen, -32, "call stack overflow at %u", pc); \
            stack[sp++] = (CallEnt){(off) + (num), (ret), (rep), (inc), (off)}; next = (off); } while (0)
        if (opc >= 0x30 || opc <= 0x1B || opc == 0x2E || opc == 0x2F) {
            /* arithmetic, MAD, CMP */
            const int mad = opc >= 0x30, madi = opc >= 0x30 && opc < 0x38;
            const int inv = !mad && opc >= 0x18 && opc <= 0x1B;
            const uint32_t desc = s->opdesc[mad ? bits(w, 0, 5) : bits(w, 0, 7)];
            unsigned i1, i2, i3 = 0, ai, dst;
            if (mad) {
                i1 = bits(w, 17, 5);
                i2 = madi ? bits(w, 12, 5) : bits(w, 10, 7);
                i3 = madi ? bits(w, 5, 7) : bits(w, 5, 5);
                ai = bits(w, 22, 2); dst = bits(w, 24, 5);
            } else {
                i1 = inv ? bits(w, 14, 5) : bits(w, 12, 7);
                i2 = inv ? bits(w, 7, 7) : bits(w, 7, 5);
                ai = bits(w, 19, 2); dst = bits(w, 21, 5);
            }
            const int off = ai ? areg[ai - 1] : 0;
            /* the address offset goes to the 7-bit source */
            const float* p1 = mad ? SRC(i1, 0) : SRC(i1, inv ? 0 : off);
            const float* p2 = mad ? SRC(i2, madi ? 0 : off) : SRC(i2, inv ? off : 0);
            const float* p3 = mad ? SRC(i3, madi ? off : 0) : NULL;
            float s1[4], s2[4], s3[4];
            for (int c = 0; c < 4; c++) {
                s1[c] = p1[bits(desc, 11 - 2 * c, 2)];
                s2[c] = p2[bits(desc, 20 - 2 * c, 2)];
                s3[c] = p3 ? p3[bits(desc, 29 - 2 * c, 2)] : 0.0f;
                if (bits(desc, 4, 1)) s1[c] = -s1[c];
                if (bits(desc, 13, 1)) s2[c] = -s2[c];
                if (bits(desc, 22, 1)) s3[c] = -s3[c];
            }
            const unsigned mask = bits(desc, 0, 4);
            float* d = dst < 0x10 ? out[dst] : tmp[dst - 0x10];
            if (dst < 0x10 && opc != 0x12 && opc != 0x2E && opc != 0x2F) {
                if (wr[dst] & mask) return fail(err, errlen, -35, "hardware rule: output o%u written twice (nothing drawn or a freeze), at %u", dst, pc);
                wr[dst] |= (uint8_t)mask;
            }
            float r[4] = {d[0], d[1], d[2], d[3]};
            if (mad) {
                for (int c = 0; c < 4; c++) r[c] = fmul(s1[c], s2[c]) + s3[c];
            } else if (opc == 0x2E || opc == 0x2F) {
                for (int c = 0; c < 2; c++) {
                    const unsigned o = c == 0 ? bits(w, 24, 3) : bits(w, 21, 3);
                    const float a = s1[c], b = s2[c];
                    cc[c] = o == 0 ? a == b : o == 1 ? a != b : o == 2 ? a < b : o == 3 ? a <= b : o == 4 ? a > b : o == 5 ? a >= b : 0;
                }
                pc = next; continue;
            } else {
                switch (opc) {
                case 0x00: for (int c = 0; c < 4; c++) r[c] = s1[c] + s2[c]; break;                      /* ADD */
                case 0x01: case 0x02: case 0x03: case 0x18: {                                             /* DP3 DP4 DPH DPHI */
                    if (opc == 0x03 || opc == 0x18) s1[3] = 1.0f;
                    float dot = 0.0f;
                    for (int c = 0; c < (opc == 0x01 ? 3 : 4); c++) dot = dot + fmul(s1[c], s2[c]);
                    for (int c = 0; c < 4; c++) r[c] = dot;
                    break;
                }
                case 0x04: case 0x19: r[0] = 1.0f; r[1] = fmul(s1[1], s2[1]); r[2] = s1[2]; r[3] = s2[3]; break;  /* DST */
                case 0x05: for (int c = 0; c < 4; c++) r[c] = exp2f(s1[0]); break;                     /* EX2 */
                case 0x06: for (int c = 0; c < 4; c++) r[c] = log2f(s1[0]); break;                     /* LG2 */
                case 0x08: for (int c = 0; c < 4; c++) r[c] = fmul(s1[c], s2[c]); break;               /* MUL */
                case 0x09: case 0x1A: for (int c = 0; c < 4; c++) r[c] = s1[c] >= s2[c] ? 1.0f : 0.0f; break;   /* SGE */
                case 0x0A: case 0x1B: for (int c = 0; c < 4; c++) r[c] = s1[c] < s2[c] ? 1.0f : 0.0f; break;    /* SLT */
                case 0x0B: for (int c = 0; c < 4; c++) r[c] = floorf(s1[c]); break;                    /* FLR */
                case 0x0C: for (int c = 0; c < 4; c++) r[c] = s1[c] > s2[c] ? s1[c] : s2[c]; break;    /* MAX */
                case 0x0D: for (int c = 0; c < 4; c++) r[c] = s1[c] < s2[c] ? s1[c] : s2[c]; break;    /* MIN */
                case 0x0E: for (int c = 0; c < 4; c++) r[c] = 1.0f / s1[0]; break;                     /* RCP */
                case 0x0F: for (int c = 0; c < 4; c++) r[c] = 1.0f / sqrtf(s1[0]); break;              /* RSQ */
                case 0x12:                                                                               /* MOVA */
                    for (int c = 0; c < 2; c++) if (mask & (8u >> c)) areg[c] = (int)s1[c];
                    pc = next; continue;
                case 0x13: for (int c = 0; c < 4; c++) r[c] = s1[c]; break;                            /* MOV */
                default: return fail(err, errlen, -33, "unsupported opcode 0x%02X at %u", opc, pc);
                }
            }
            for (int c = 0; c < 4; c++) if (mask & (8u >> c)) d[c] = pica_vsh_f24 ? pica_f24_round(r[c], pica_vsh_f24) : r[c];
            pc = next; continue;
        }
        /* flow control */
        const unsigned num = bits(w, 0, 8), dest = bits(w, 10, 12), fop = bits(w, 22, 2);
        const int refy = (int)bits(w, 24, 1), refx = (int)bits(w, 25, 1);
        const int r0 = refx == cc[0], r1 = refy == cc[1];
        const int cond = fop == 0 ? (r0 || r1) : fop == 1 ? (r0 && r1) : fop == 2 ? r0 : r1;
        const int bval = (u->b >> bits(w, 22, 4)) & 1;
        switch (opc) {
        case 0x21: break;                                                       /* NOP */
        case 0x22:                                                              /* END */
            for (unsigned i = 0; i < s->nout; i++)
                for (int c = 0; c < 4; c++)
                    if (s->out[i].reg < 16 && (s->out[i].mask >> c & 1) && !(wr[s->out[i].reg] >> (3 - c) & 1))
                        return fail(err, errlen, -36, "hardware rule: output o%u component %u never written", s->out[i].reg, (unsigned)c);
            if (st) st->instr += n;
            return 0;
        case 0x24: CALL(dest, num, pc + 1, 0, 0); break;                        /* CALL */
        case 0x25: if (cond) CALL(dest, num, pc + 1, 0, 0); break;              /* CALLC */
        case 0x26: if (bval) CALL(dest, num, pc + 1, 0, 0); break;              /* CALLU */
        case 0x27:                                                              /* IFU */
            if (bval) CALL(pc + 1, dest - pc - 1, dest + num, 0, 0); else CALL(dest, num, dest + num, 0, 0);
            break;
        case 0x28:                                                              /* IFC */
            if (cond) CALL(pc + 1, dest - pc - 1, dest + num, 0, 0); else CALL(dest, num, dest + num, 0, 0);
            break;
        case 0x29: {                                                            /* LOOP */
            const uint8_t* iv = u->i[bits(w, 22, 2)];
            areg[2] = iv[1];
            CALL(pc + 1, dest - pc, dest + 1, iv[0], iv[2]);
            break;
        }
        case 0x2C: if (cond) next = dest; break;                                /* JMPC */
        case 0x2D: if (bval == !(num & 1)) next = dest; break;                  /* JMPU */
        default: return fail(err, errlen, -34, "unsupported flow opcode 0x%02X at %u", opc, pc);
        }
        pc = next;
#undef CALL
    }
#undef SRC
}

void pica_vsh_output(const PicaShbin* s, const float out[16][4], unsigned sem, float v[4])
{
    v[0] = v[1] = v[2] = v[3] = 0.0f;
    for (unsigned i = 0; i < s->nout; i++)
        if (s->out[i].type == sem && s->out[i].reg < 16)
            for (int c = 0; c < 4; c++) if (s->out[i].mask & (1u << c)) v[c] = out[s->out[i].reg][c];
}

float pica_attr_fill[4] = {0.0f, 0.0f, 0.0f, 1.0f};
void pica_load_attr(const uint8_t* p, unsigned fmt, unsigned cnt, float v[4])
{
    for (int c = 0; c < 4; c++) v[c] = pica_attr_fill[c];
    for (unsigned c = 0; c < cnt && c < 4; c++) {
        switch (fmt) {
        case 0: v[c] = (float)(int8_t)p[c]; break;
        case 1: v[c] = (float)p[c]; break;
        case 2: v[c] = (float)(int16_t)rd16(p + 2 * c); break;
        default: v[c] = f32u(rd32(p + 4 * c)); break;
        }
    }
}
