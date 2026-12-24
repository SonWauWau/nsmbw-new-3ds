/* wii_axfx.c - see wii_axfx.h */
#include "wii_axfx.h"
#include "wii_mem.h"
#include <string.h>

#define LD32 wii_load_u32_inline
#define LD16 wii_load_u16_inline
#define ST32 wii_store_u32_inline
#define ST16 wii_store_u16_inline

static inline uint32_t rd(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return WII_BSWAP32(v); }
static inline void wr(uint8_t* p, uint32_t v) { v = WII_BSWAP32(v); memcpy(p, &v, 4); }
/* mullw + srawi 7: the product wraps at 32 bits, then an arithmetic shift */
static inline uint32_t mul7(uint32_t a, uint32_t b) { return (uint32_t)((int32_t)(a * b) >> 7); }
static inline uint32_t sar7(uint32_t a) { return (uint32_t)((int32_t)a >> 7); }

enum { N = 96 };

/* one channel of the echo without extra input / send buffers; line and buf do not overlap (checked by the caller) */
static uint32_t delay_channel(uint8_t* restrict line, uint8_t* restrict buf, uint32_t pos, uint32_t len, uint32_t lpf, uint32_t fb, uint32_t out, uint32_t last)
{
    const uint32_t keep = 128u - lpf;
    for (uint32_t left = N; left;) {
        uint32_t run = pos < len ? len - pos : 1;                /* up to the wrap */
        if (run > left) run = left;
        uint8_t *l = line + 4 * pos, *b = buf + 4 * (N - left), *const end = b + 4 * run;
        for (; b != end; b += 4, l += 4) {
            const uint32_t d = rd(l);
            last = sar7(keep * rd(b) + lpf * last);
            wr(l, last + mul7(d, fb));
            wr(b, mul7(d, out));
        }
        left -= run; pos += run;
        if (pos >= len) pos = 0;
    }
    return last;
}
static int apart(const uint8_t* a, uint32_t an, const uint8_t* b, uint32_t bn) { return a + an <= b || b + bn <= a; }

int wii_axfx_delay(uint32_t bus, uint32_t st)
{
    const uint32_t active = LD32(st + 52);
    if (active) { ST32(st + 52, active & ~2u); return 1; }       /* not ready / being changed: buffers pass through */
    const uint32_t lpf = LD32(st + 40), keep = 128u - lpf, fb = LD32(st + 24), out = LD32(st + 44), send = LD32(st + 48);
    const uint32_t len = LD32(st + 16), in = LD32(st + 72), ext = LD32(st + 76);
    uint32_t pos = LD32(st + 12), last[3], i;
    uint8_t *line[3], *buf[3], *add[3] = {0, 0, 0}, *snd[3] = {0, 0, 0};
    /* The positions used are pos .. at most pos+95, wrapping to 0 at len; the original indexes without any check too. */
    const uint32_t span = pos >= len ? pos + N : (len > pos + N ? pos + N : len);
    for (unsigned c = 0; c < 3; c++) {
        line[c] = wii_translate(LD32(st + 4 * c), span * 4);
        buf[c] = wii_translate(LD32(bus + 4 * c), N * 4);
        if (in) { add[c] = wii_translate(LD32(in + 4 * c), N * 4); if (!add[c]) return 0; }
        if (ext) { snd[c] = wii_translate(LD32(ext + 4 * c), N * 4); if (!snd[c]) return 0; }
        if (!line[c] || !buf[c]) return 0;
        last[c] = LD32(st + 28 + 4 * c);
    }
    int simple = !in && !ext;
    for (unsigned c = 0; c < 3 && simple; c++)
        for (unsigned d = 0; d < 3; d++)
            simple &= apart(line[c], span * 4, buf[d], N * 4) && (c == d || (apart(line[c], span * 4, line[d], span * 4) && apart(buf[c], N * 4, buf[d], N * 4)));
    if (simple) {                                                 /* the game's case: channel by channel */
        for (unsigned c = 0; c < 3; c++) last[c] = delay_channel(line[c], buf[c], pos, len, lpf, fb, out, last[c]);
        for (i = 0; i < N; i++) if (++pos >= len) pos = 0;
    } else for (i = 0; i < N; i++) {
        const uint32_t d0 = rd(line[0] + 4 * pos), d1 = rd(line[1] + 4 * pos), d2 = rd(line[2] + 4 * pos);
        uint32_t s0 = rd(buf[0] + 4 * i), s1 = rd(buf[1] + 4 * i), s2 = rd(buf[2] + 4 * i);
        if (in) { s0 += rd(add[0] + 4 * i); s1 += rd(add[1] + 4 * i); s2 += rd(add[2] + 4 * i); }
        last[0] = sar7(keep * s0 + lpf * last[0]);
        last[1] = sar7(keep * s1 + lpf * last[1]);
        last[2] = sar7(keep * s2 + lpf * last[2]);
        wr(line[0] + 4 * pos, last[0] + mul7(d0, fb));
        wr(line[1] + 4 * pos, last[1] + mul7(d1, fb));
        wr(line[2] + 4 * pos, last[2] + mul7(d2, fb));
        if (++pos >= len) pos = 0;
        wr(buf[0] + 4 * i, mul7(d0, out)); wr(buf[1] + 4 * i, mul7(d1, out)); wr(buf[2] + 4 * i, mul7(d2, out));
        if (ext) { wr(snd[0] + 4 * i, mul7(d0, send)); wr(snd[1] + 4 * i, mul7(d1, send)); wr(snd[2] + 4 * i, mul7(d2, send)); }
    }
    ST32(st + 12, pos);
    for (unsigned c = 0; c < 3; c++) ST32(st + 28 + 4 * c, last[c]);
    return 1;
}

void wii_axfx_reverb_off(uint32_t bus, uint32_t st)
{
    const uint32_t active = LD32(st + 268);
    if (active) { ST32(st + 268, active & ~2u); return; }
    for (unsigned c = 0; c < 3; c++) {
        uint8_t* p = wii_translate(LD32(bus + 4 * c), N * 4);
        if (p) memset(p, 0, N * 4);
    }
}

/* ---- voices ---- r13 offsets of the AX library's small data */
enum { SD_BUDGET = -20576, SD_USED = -20580, SD_SYNCS = -20584, SD_NVOICES = -20588, SD_PBS = -20600, SD_LISTCOST = -20764,
       SD_DROPPED = -20864, AX_STACKS = (int)0x80378C10, COST_MIX = (int)0x8032E398, COST_RMT = (int)0x8032E418, PBSIZE = 320 };

static const int16_t depop_sd[20] = {
    -20604, -20616, -20628, -20640, -20608, -20620, -20632, -20644, -20612, -20624, -20636, -20648,    /* PB +82.. */
    -20652, -20656, -20660, -20664, -20668, -20672, -20676, -20680 };                                  /* PB +250.. */

static void depop_add(uint32_t pb, uint32_t sda)      /* 801A2450 */
{
    for (unsigned i = 0; i < 20; i++) {
        const uint32_t a = sda + (uint32_t)(int32_t)depop_sd[i];
        ST32(a, LD32(a) + (uint32_t)(int32_t)(int16_t)LD16(pb + (i < 12 ? 82 + 2 * i : 250 + 2 * (i - 12))));
    }
}

static inline uint32_t rd16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return WII_BSWAP16(v); }

/* 801A25C0; V: the voice, d: the DSP's parameter block (host pointers). The game's copy is at V + 40. */
static void sync_voice(const uint8_t* V, uint8_t* const d)
{
    const uint32_t what = rd(V + 28);
    uint8_t* const p = (uint8_t*)V + 40;
#define TO_DSP(at, n) memcpy(d + (at), p + (at), (n))
#define FROM_DSP(at, n) memcpy(p + (at), d + (at), (n))
    if (!what) { FROM_DSP(16, 2); FROM_DSP(106, 2); FROM_DSP(122, 4); return; }
    if (what & 0x80000000u) { TO_DSP(0, PBSIZE); return; }
    if (what & 0x1) TO_DSP(8, 4);
    if (what & 0x2) TO_DSP(12, 4);
    if (what & 0x4) TO_DSP(16, 2); else FROM_DSP(16, 2);
    if (what & 0x8) TO_DSP(18, 2);
    if (what & 0x10) TO_DSP(20, 48);
    if (what & 0x40) TO_DSP(78, 4);
    else if (what & 0x20) {
        TO_DSP(68, 14);
        uint8_t* itd = wii_translate(rd(V + 36), 64);
        if (itd) memset(itd, 0, 64);
    }
    if (what & 0x80) TO_DSP(82, 24);
    if (what & 0x200) { FROM_DSP(106, 2); TO_DSP(108, 2); }
    else if (what & 0x100) TO_DSP(106, 4);
    if (what & 0x7800) {
        if (what & 0x800) TO_DSP(110, 2);
        if (what & 0x1000) TO_DSP(114, 4);
        if (what & 0x2000) TO_DSP(118, 4);
        if (what & 0x4000) TO_DSP(122, 4); else FROM_DSP(122, 4);
    } else if (what & 0x400) TO_DSP(110, 16);
    else FROM_DSP(122, 4);
    if (what & 0x8000) TO_DSP(126, 40);
    if (what & 0x20000) TO_DSP(166, 4); else if (what & 0x10000) TO_DSP(166, 14);
    if (what & 0x40000) TO_DSP(180, 6);
    if (what & 0x100000) TO_DSP(190, 4); else if (what & 0x80000) TO_DSP(186, 8);
    if (what & 0x400000) TO_DSP(204, 10); else if (what & 0x200000) TO_DSP(194, 20);
    if (what & 0x800000) TO_DSP(214, 2);
    if (what & 0x1000000) TO_DSP(216, 2);
    if (what & 0x2000000) TO_DSP(218, 32);
    if (what & 0x4000000) TO_DSP(250, 16);
    if (what & 0x8000000) TO_DSP(266, 10);
    if (what & 0x20000000) TO_DSP(280, 4);
    else if (what & 0x40000000) TO_DSP(286, 10);
    else if (what & 0x10000000) TO_DSP(276, 20);
#undef TO_DSP
#undef FROM_DSP
}

static inline uint32_t rotl(uint32_t x, unsigned n) { return n ? x << n | x >> (32 - n) : x; }

/* Most of the 96 voices are silent: a voice costs a few loads then. A voice or block outside RAM (never seen; the lists
 * are the AX library's own) ends the walk of its list. */
enum { VOICESIZE = 40 + PBSIZE };
void wii_ax_sync_voices(uint32_t cycles, uint32_t sda)
{
    const uint32_t pbs = LD32(sda + SD_PBS), budget = LD32(sda + SD_BUDGET);
    uint32_t syncs = 0;
    uint32_t used = LD32(sda + SD_LISTCOST) + LD32(sda + SD_NVOICES) * 600 + cycles + 32;
    for (uint32_t prio = 31; prio; prio--)
        for (uint32_t v = LD32((uint32_t)AX_STACKS + 4 * prio), next; v; v = next) {
            uint8_t* const V = wii_translate(v, VOICESIZE);
            if (!V) break;
            const uint32_t pb = pbs + rd(V + 24) * PBSIZE;
            uint8_t* const D = wii_translate(pb, PBSIZE);
            if (!D) break;
            const int itd = rd16(V + 108) == 1;
            if (itd) used += 129;
            if (rd(V + 32)) { depop_add(pb, sda); wr(V + 32, 0); }
            if (rd16(V + 56) == 1) {                    /* playing: count its DSP time */
                used += 387;
                if (rd16(V + 226)) used += 309;
                if (rd16(V + 234)) used += 1024;
                if (itd) used += 27;
                const uint32_t src = rd16(V + 48), ratio = rd(V + 206);
                const uint32_t in = ((ratio << 9) + 0x8000u) >> 16;
                used += src == 0 ? in + 1561 : src == 1 ? in + 1466 : 605;
                const uint32_t mix = rd(V + 52);
                used += LD32((uint32_t)COST_MIX + (rotl(mix, 13) & 0x7C)) + LD32((uint32_t)COST_MIX + (rotl(mix, 2) & 0x7C)) +
                        LD32((uint32_t)COST_MIX + (rotl(mix, 8) & 0x7C)) + LD32((uint32_t)COST_MIX + (rotl(mix, 18) & 0x7C));
                if (rd16(V + 254) == 1) {               /* remote speaker */
                    const uint32_t k = rd16(V + 316), m = rd16(V + 256);
                    used += 613 + (k == 1 ? 118 : k == 2 ? 834 : 0);
                    for (unsigned s = 0; s < 8; s++) used += LD32((uint32_t)COST_RMT + (rotl(m, (20 + 2 * s) & 31) & 0xC));
                }
                if (budget > used) { sync_voice(V, D); syncs++; }
                else {                                  /* over the DSP's budget: stop the voice */
                    if (rd16(D + 16) == 1) depop_add(pb, sda);
                    memset(V + 56, 0, 2);
                    memset(D + 16, 0, 2);
                    wr(V + 8, LD32(sda + SD_DROPPED));
                    ST32(sda + SD_DROPPED, v);
                }
            } else { sync_voice(V, D); syncs++; }
            wr(V + 28, 0);
            next = rd(V);
        }
    ST32(sda + SD_SYNCS, syncs);
    ST32(sda + SD_USED, used);
    for (uint32_t v = LD32((uint32_t)AX_STACKS), next; v; v = next) {      /* free voices */
        uint8_t* const V = wii_translate(v, VOICESIZE);
        if (!V) break;
        const uint32_t pb = pbs + rd(V + 24) * PBSIZE;
        if (rd(V + 32)) { depop_add(pb, sda); wr(V + 32, 0); }
        ST16(pb + 16, 0);
        next = rd(V);
    }
}
