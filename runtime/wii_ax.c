/* wii_ax.c - see wii_ax.h */
#include "wii_ax.h"
#include "wii_mem.h"
#include <stdio.h>
#include <string.h>

WiiAxStats wii_ax_stats;
void (*wii_ax_sink)(const int16_t* lr, unsigned n);
int wii_ax_mix_on = 1;
int32_t wii_ax_bus[AX_BUSES][WII_AX_SAMPLES];
static uint8_t bus_used[AX_BUSES];      /* 0 = known to be all zero (SETUP left it at 0 and no voice was added) */

static struct { uint16_t main_vol, aux_vol[3]; unsigned comp_pos; } st = { 0x8000, { 0x8000, 0x8000, 0x8000 }, 0 };
void wii_ax_reset(void)
{
    st.main_vol = st.aux_vol[0] = st.aux_vol[1] = st.aux_vol[2] = 0x8000;
    st.comp_pos = 0;
}

/* A PB and the buffers are plain RAM: translated once, then big-endian accesses through the host pointer. */
static inline uint16_t g16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return WII_BSWAP16(v); }
static inline uint32_t g32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return WII_BSWAP32(v); }
static inline void     p16(uint8_t* p, uint16_t v) { v = WII_BSWAP16(v); memcpy(p, &v, 2); }
static inline void     p32(uint8_t* p, uint32_t v) { v = WII_BSWAP32(v); memcpy(p, &v, 4); }

static int fail(char* err, size_t n, const char* fmt, uint32_t a, uint32_t b)
{
    if (err && n) snprintf(err, n, fmt, a, b);
    return -1;
}
static inline int32_t clamp16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
static inline int32_t clamp16s(int32_t v) { return v > 32767 ? 32767 : v < -32767 ? -32767 : v; }   /* the DSP's mixer range */

typedef struct Voice {
    const uint8_t* pb;
    uint32_t addr, cur, end, loop;
    uint16_t fmt, looping, stream, pred_scale, running;
    int32_t  yn1, yn2;
} Voice;

/* The end sample was just played. The DSP accelerator wraps to the loop address in BOTH cases; a non-looping voice then
 * stops there. NW4R depends on it: one-shot waves get the loop address of its zero buffer, and NW4R's "voice finished"
 * test (sub_80261E70 from sub_80280870) is "current address inside the zero buffer", not the PB state. Leaving cur past
 * the end kept every NW4R one-shot "playing" forever (dScGameSetup_c hung in StateID_VoiceEndWait).
 * The loop predictor/scale is taken for streams too (the buffer wrap lands behind a frame header; NW4R refreshes the
 * PB's loop value for every buffer, seen in RAM), only the two history samples are the running ones for a stream. */
static void at_end(Voice* v)
{
    v->cur = v->loop;
    if (v->looping) {
        wii_ax_stats.loops++;
        v->pred_scale = g16(v->pb + AXPB_LOOP_PRED_SCALE);
        if (!v->stream) {
            v->yn1 = (int16_t)g16(v->pb + AXPB_LOOP_YN1);
            v->yn2 = (int16_t)g16(v->pb + AXPB_LOOP_YN2);
        }
    } else {
        v->running = 0;
        wii_ax_stats.voices_ended++;
    }
}

/* Reads the next n input samples into dst; after the end of a non-looping voice the rest is silence. Sample memory is
 * addressed physically (wii_translate masks the virtual bits anyway). */
static int fetch(Voice* v, int16_t* dst, unsigned n, char* err, size_t en)
{
    while (n) {
        if (!v->running) { memset(dst, 0, n * sizeof *dst); return 0; }
        /* run = samples up to the end address, the end of the ADPCM frame, or n */
        const uint32_t left = v->cur <= v->end ? v->end - v->cur : 0xFFFFFFFFu;   /* past the end: no end to meet */
        if (v->fmt == AX_FMT_ADPCM) {
            const uint32_t frame = v->cur & ~15u;
            const uint8_t* h = wii_translate(frame >> 1, 8);
            if (!h) return fail(err, en, "AX PB 0x%08X: ADPCM frame at nibble 0x%08X not in RAM", v->addr, v->cur);
            unsigned i = v->cur & 15;
            if (i == 0) {                                                    /* frame header: predictor/scale byte */
                v->pred_scale = h[0];
                i = 2; v->cur += 2;
                if (left < 2) { at_end(v); continue; }                       /* an end inside the header: no sample */
            }
            unsigned run = 16 - i;
            const uint32_t to_end = v->cur <= v->end ? v->end - v->cur + 1 : 0xFFFFFFFFu;
            if (run > n) run = n;
            if (run > to_end) run = to_end;
            const unsigned idx = (v->pred_scale >> 4) & 7, sh = v->pred_scale & 15;
            const int32_t c1 = (int16_t)g16(v->pb + AXPB_COEFS + 4 * idx), c2 = (int16_t)g16(v->pb + AXPB_COEFS + 4 * idx + 2);
            int32_t y1 = v->yn1, y2 = v->yn2;
            for (unsigned k = 0; k < run; k++, i++) {
                const int32_t nib = (int32_t)((uint32_t)h[i >> 1] << ((i & 1) ? 28 : 24)) >> 28;
                /* unsigned sums: two full-scale products can pass 2^31 by one step, the DSP wraps as well */
                const int32_t pred = (int32_t)((uint32_t)(c1 * y1) + (uint32_t)(c2 * y2) + 1024u) >> 11;
                const int32_t s = clamp16(nib * (1 << sh) + pred);
                y2 = y1; y1 = s;
                dst[k] = (int16_t)s;
            }
            v->yn1 = y1; v->yn2 = y2;
            dst += run; n -= run;
            const int ended = run == to_end;
            v->cur += run;
            if (ended) at_end(v);
        } else if (v->fmt == AX_FMT_PCM16 || v->fmt == AX_FMT_PCM8) {
            const unsigned sz = v->fmt == AX_FMT_PCM16 ? 2 : 1;
            unsigned run = n;
            if (left != 0xFFFFFFFFu && run > left + 1) run = left + 1;
            const uint8_t* h = wii_translate(v->cur * sz, run * sz);
            if (!h) return fail(err, en, sz == 2 ? "AX PB 0x%08X: PCM16 sample 0x%08X not in RAM"
                                                 : "AX PB 0x%08X: PCM8 sample 0x%08X not in RAM", v->addr, v->cur);
            if (sz == 2) for (unsigned k = 0; k < run; k++) dst[k] = (int16_t)g16(h + 2 * k);
            else         for (unsigned k = 0; k < run; k++) dst[k] = (int16_t)((int8_t)h[k] * 256);
            dst += run; n -= run;
            v->cur += run;
            if (left != 0xFFFFFFFFu && run == left + 1) at_end(v);
        } else {
            return fail(err, en, "AX PB 0x%08X: sample format 0x%X not modelled", v->addr, v->fmt);
        }
    }
    return 0;
}

#define FETCH_MAX 1024                  /* input samples per call; a higher ratio is split over several */

/* n output samples through the sample rate converter. last[4] = the 4 input samples before (kept in the PB): the
 * output lies between the two oldest of the newest four, like the DSP's filter window. */
static int resample(Voice* v, int16_t* out, unsigned n, uint32_t ratio, uint32_t* frac, int16_t last[4], unsigned src, char* err, size_t en)
{
    static int16_t in[4 + FETCH_MAX];
    if (src == AX_SRC_NONE) {                                       /* 32 kHz material: no conversion */
        if (fetch(v, out, n, err, en)) return -1;
        for (unsigned i = 0; i < 4; i++) last[i] = n >= 4 - i ? out[n - 4 + i] : last[i + n];
        return 0;
    }
    if (ratio > (uint32_t)FETCH_MAX << 16) return fail(err, en, "AX PB 0x%08X: sample ratio 0x%08X too high", v->addr, ratio);
    while (n) {
        unsigned m = n;
        if (ratio) {
            const uint64_t fit = (((uint64_t)FETCH_MAX << 16) - *frac) / ratio;
            if (fit < m) m = (unsigned)fit;
        }
        if (!m) m = 1;
        const unsigned need = (unsigned)((*frac + (uint64_t)ratio * m) >> 16);
        memcpy(in, last, 4 * sizeof *in);
        if (fetch(v, in + 4, need, err, en)) return -1;
        uint32_t pos = *frac;
        const int16_t* p = in;
        if (ratio < 0x10000) {                                      /* common: at most one input sample per output */
            for (unsigned i = 0; i < m; i++) {
                pos += ratio; p += pos >> 16; pos &= 0xFFFF;
                const int32_t a = p[0];
                out[i] = (int16_t)(a + (((p[1] - a) * (int32_t)(pos >> 1)) >> 15));
            }
        } else if (ratio == 0x10000 && !pos) {
            memcpy(out, in + 1, m * sizeof *out);
            p += m;
        } else {
            for (unsigned i = 0; i < m; i++) {
                pos += ratio; p += pos >> 16; pos &= 0xFFFF;
                const int32_t a = p[0];
                out[i] = (int16_t)(a + (((p[1] - a) * (int32_t)(pos >> 1)) >> 15));
            }
        }
        *frac = pos;
        memcpy(last, in + need, 4 * sizeof *in);
        out += m; n -= m;
    }
    return 0;
}

/* bus += sample * volume (1.15); returns the volume after the ramp, *dpop = the last value added */
static uint16_t mix_add(int32_t* restrict bus, const int16_t* restrict s, unsigned n, uint16_t vol, uint16_t delta, int16_t* dpop)
{
    int32_t x = 0;
    if (!delta && vol <= 0x8000) {
        if (!vol) { *dpop = 0; return vol; }
        const int32_t v = vol;
        for (unsigned i = 0; i < n; i++) bus[i] += x = (s[i] * v) >> 15;
        *dpop = (int16_t)clamp16s(x);
        return vol;
    }
    for (unsigned i = 0; i < n; i++) {
        bus[i] += x = clamp16s((s[i] * (int32_t)vol) >> 15);
        vol = (uint16_t)(vol + delta);
    }
    *dpop = (int16_t)x;
    return vol;
}

/* PB pair -> its "on" and "ramp" bits in the mixer control word (NW4R SetMix 80264400) */
static const uint32_t MIX_ON[AX_BUSES]   = { 1u << 0, 1u << 1, 1u << 16, 1u << 17, 1u << 21, 1u << 22, 1u << 26, 1u << 27, 1u << 3, 1u << 19, 1u << 24, 1u << 29 };
static const uint32_t MIX_RAMP[AX_BUSES] = { 1u << 2, 1u << 2, 1u << 18, 1u << 18, 1u << 23, 1u << 23, 1u << 28, 1u << 28, 1u << 4, 1u << 20, 1u << 25, 1u << 30 };

static int run_voice(uint32_t addr, uint8_t* pb, unsigned n, char* err, size_t en)
{
    if (g16(pb + AXPB_RUNNING) != 1) return 0;
    Voice v;
    v.pb = pb; v.addr = addr;
    v.cur = g32(pb + AXPB_CUR_ADDR); v.end = g32(pb + AXPB_END_ADDR); v.loop = g32(pb + AXPB_LOOP_ADDR);
    v.fmt = g16(pb + AXPB_FORMAT); v.looping = g16(pb + AXPB_LOOPING);
    v.stream = g16(pb + AXPB_IS_STREAM); v.running = 1;
    v.pred_scale = g16(pb + AXPB_PRED_SCALE);
    v.yn1 = (int16_t)g16(pb + AXPB_YN1); v.yn2 = (int16_t)g16(pb + AXPB_YN2);
    uint32_t frac = g16(pb + AXPB_FRAC);
    uint16_t vol = g16(pb + AXPB_VOL);
    const uint16_t dvol = g16(pb + AXPB_VOL_DELTA);
    const unsigned src = g16(pb + AXPB_SRC_TYPE);
    int16_t last[4], s[WII_AX_SAMPLES];
    for (int i = 0; i < 4; i++) last[i] = (int16_t)g16(pb + AXPB_LAST_SAMPLES + 2 * i);

    wii_ax_stats.voice_frames++;
    wii_ax_stats.src4tap += src == AX_SRC_4TAP;
    if (resample(&v, s, n, g32(pb + AXPB_RATIO), &frac, last, src, err, en)) return -1;

    p32(pb + AXPB_CUR_ADDR, v.cur);
    p16(pb + AXPB_PRED_SCALE, v.pred_scale);
    p16(pb + AXPB_YN1, (uint16_t)v.yn1); p16(pb + AXPB_YN2, (uint16_t)v.yn2);
    p16(pb + AXPB_FRAC, (uint16_t)frac);
    for (int i = 0; i < 4; i++) p16(pb + AXPB_LAST_SAMPLES + 2 * i, (uint16_t)last[i]);
    if (!v.running) p16(pb + AXPB_RUNNING, 0);
    p16(pb + AXPB_VOL, (uint16_t)(vol + n * dvol));
    if (!wii_ax_mix_on) return 0;

    if (dvol || vol > 0x8000)
        for (unsigned i = 0; i < n; i++) { s[i] = (int16_t)clamp16s((s[i] * (int32_t)vol) >> 15); vol = (uint16_t)(vol + dvol); }
    else
        for (unsigned i = 0; i < n; i++) s[i] = (int16_t)((s[i] * (int32_t)vol) >> 15);

    if (g16(pb + AXPB_LPF)) {
        wii_ax_stats.lpf++;
        int32_t y = (int16_t)g16(pb + AXPB_LPF + 2);
        const int32_t a0 = (int16_t)g16(pb + AXPB_LPF + 4), b0 = (int16_t)g16(pb + AXPB_LPF + 6);
        for (unsigned i = 0; i < n; i++) s[i] = (int16_t)(y = clamp16((int32_t)((uint32_t)(a0 * s[i]) + (uint32_t)(b0 * y)) >> 15));
        p16(pb + AXPB_LPF + 2, (uint16_t)y);
    }
    if (g16(pb + AXPB_BIQUAD)) {
        wii_ax_stats.biquad++;
        int32_t f[9];                                               /* xn1 xn2 yn1 yn2 b0 b1 b2 a1 a2 */
        for (int i = 0; i < 9; i++) f[i] = (int16_t)g16(pb + AXPB_BIQUAD + 2 + 2 * i);
        for (unsigned i = 0; i < n; i++) {
            const int32_t x = s[i];
            const int64_t y = (int64_t)f[4] * x + (int64_t)f[5] * f[0] + (int64_t)f[6] * f[1] + (int64_t)f[7] * f[2] + (int64_t)f[8] * f[3];
            f[1] = f[0]; f[0] = x; f[3] = f[2];
            f[2] = (int32_t)(y >> 14); f[2] = clamp16(f[2]);
            s[i] = (int16_t)f[2];
        }
        for (int i = 0; i < 4; i++) p16(pb + AXPB_BIQUAD + 2 + 2 * i, (uint16_t)f[i]);
    }
    wii_ax_stats.itd += g16(pb + AXPB_ITD) != 0;

    const uint32_t ctl = g32(pb + AXPB_MIXER_CONTROL);
    for (int b = 0; b < AX_BUSES; b++) {
        if (!(ctl & MIX_ON[b])) continue;
        uint8_t* m = pb + AXPB_MIXER + 4 * b;
        int16_t d;
        bus_used[b] = 1;
        const uint16_t mv = g16(m), nv = mix_add(wii_ax_bus[b], s, n, mv, (ctl & MIX_RAMP[b]) ? g16(m + 2) : 0, &d);
        if (nv != mv) p16(m, nv);
        p16(pb + AXPB_DPOP + 2 * b, (uint16_t)d);
        wii_ax_stats.mixed++;
    }
    return 0;
}

int wii_ax_run_voice(uint32_t pb, unsigned n, char* err, size_t en)
{
    uint8_t* h = wii_translate(pb, AXPB_SIZE);
    if (!h) return fail(err, en, "AX PB 0x%08X not in RAM (list entry %u)", pb, 0);
    return run_voice(pb, h, n > WII_AX_SAMPLES ? WII_AX_SAMPLES : n, err, en);
}

static int process_pbs(uint32_t pb, char* err, size_t n)
{
    for (unsigned k = 0; pb; k++) {
        if (k == WII_AX_MAX_PBS) return fail(err, n, "AX PB list longer than %u PBs (cycle?) at 0x%08X", WII_AX_MAX_PBS, pb);
        uint8_t* h = wii_translate(pb, AXPB_SIZE);
        if (!h) return fail(err, n, "AX PB 0x%08X not in RAM (list entry %u)", pb, k);
        if (run_voice(pb, h, WII_AX_SAMPLES, err, n)) return -1;
        wii_ax_stats.pbs++;
        pb = g32(h + AXPB_NEXT);
    }
    return 0;
}

/* SETUP: every bus starts at (s32 value, s16 step) instead of 0: the fade-out of voices cut since the last frame */
static const uint8_t SETUP_ORDER[AX_BUSES] = { AX_L, AX_R, AX_S, AX_AL, AX_AR, AX_AS, AX_BL, AX_BR, AX_BS, AX_CL, AX_CR, AX_CS };
static int cmd_setup(uint32_t a, char* err, size_t n)
{
    const uint8_t* h = wii_translate(a, 6 * AX_BUSES);
    if (!h) return fail(err, n, "AX SETUP block 0x%08X not in RAM%.0u", a, 0);
    for (int b = 0; b < AX_BUSES; b++, h += 6) {
        int32_t* bus = wii_ax_bus[SETUP_ORDER[b]];
        int32_t v = (int32_t)g32(h);
        const int32_t d = (int16_t)g16(h + 4);
        uint8_t* used = &bus_used[SETUP_ORDER[b]];
        if (!v) { if (*used) memset(bus, 0, sizeof wii_ax_bus[0]); *used = 0; continue; }
        *used = 1;
        for (unsigned i = 0; i < WII_AX_SAMPLES; i++, v += d) bus[i] = v;
    }
    return 0;
}

static int cmd_add_to_lr(uint32_t a, char* err, size_t n)
{
    const uint8_t* h = wii_translate(a, 4 * WII_AX_SAMPLES);
    if (!h) return fail(err, n, "AX ADD_TO_LR buffer 0x%08X not in RAM%.0u", a, 0);
    bus_used[AX_L] = bus_used[AX_R] = 1;
    for (unsigned i = 0; i < WII_AX_SAMPLES; i++) {
        const int32_t v = (int32_t)g32(h + 4 * i);
        wii_ax_bus[AX_L][i] += v; wii_ax_bus[AX_R][i] += v;
    }
    return 0;
}

enum { UNITY = 0x8000 };             /* scale(s, UNITY) == s */
static inline int32_t scale(int32_t s, uint32_t vol) { return (int32_t)(((int64_t)s * vol) >> 15); }
/* volume at sample i of a ramp that reaches to at the last sample */
static inline uint32_t ramp(uint32_t from, uint32_t to, unsigned i) { return (uint32_t)((int32_t)from + ((int32_t)to - (int32_t)from) * (int32_t)(i + 1) / WII_AX_SAMPLES); }

static const uint8_t AUX_BUS[3][3] = { { AX_AL, AX_AR, AX_AS }, { AX_BL, AX_BR, AX_BS }, { AX_CL, AX_CR, AX_CS } };
static const uint8_t MAIN_BUS[3] = { AX_L, AX_R, AX_S };
static int cmd_mix_aux(int aux, uint16_t vol, uint32_t send, uint32_t ret, char* err, size_t n)
{
    uint8_t* w = wii_translate(send, 12 * WII_AX_SAMPLES);
    const uint8_t* r = wii_translate(ret, 12 * WII_AX_SAMPLES);
    if (!w || !r) return fail(err, n, "AX AUX buffers 0x%08X / 0x%08X not in RAM", send, ret);
    const uint32_t from = st.aux_vol[aux];
    st.aux_vol[aux] = vol;
    for (int c = 0; c < 3; c++, w += 4 * WII_AX_SAMPLES) {
        const int32_t* bus = wii_ax_bus[AUX_BUS[aux][c]];
        if (!bus_used[AUX_BUS[aux][c]]) { memset(w, 0, 4 * WII_AX_SAMPLES); continue; }
        for (unsigned i = 0; i < WII_AX_SAMPLES; i++) p32(w + 4 * i, (uint32_t)bus[i]);
    }
    for (int c = 0; c < 3; c++, r += 4 * WII_AX_SAMPLES) {
        uint32_t any = 0, x[4];
        for (unsigned i = 0; i < 4 * WII_AX_SAMPLES; i += 16) { memcpy(x, r + i, 16); any |= x[0] | x[1] | x[2] | x[3]; }
        if (!any) continue;                                         /* the effect returned silence */
        int32_t* bus = wii_ax_bus[MAIN_BUS[c]];
        bus_used[MAIN_BUS[c]] = 1;
        if (from == UNITY && vol == UNITY) for (unsigned i = 0; i < WII_AX_SAMPLES; i++) bus[i] += (int32_t)g32(r + 4 * i);
        else if (from == vol) for (unsigned i = 0; i < WII_AX_SAMPLES; i++) bus[i] += scale((int32_t)g32(r + 4 * i), vol);
        else for (unsigned i = 0; i < WII_AX_SAMPLES; i++) bus[i] += scale((int32_t)g32(r + 4 * i), ramp(from, vol, i));
    }
    return 0;
}

/* Limiter: a frame with a sample over the threshold gets an attack ramp down, the frames after it the release ramps. */
static int cmd_compressor(uint16_t threshold, uint16_t release, uint32_t table, char* err, size_t n)
{
    int32_t *l = wii_ax_bus[AX_L], *r = wii_ax_bus[AX_R], top = 0;
    for (unsigned i = 0; i < WII_AX_SAMPLES; i++) {
        const int32_t a = l[i] < 0 ? -l[i] : l[i], b = r[i] < 0 ? -r[i] : r[i];
        if (a > top) top = a;
        if (b > top) top = b;
    }
    enum { ATTACK = 11 };
    unsigned row;
    if (top > (int32_t)threshold) { row = st.comp_pos; st.comp_pos = release; }
    else if (st.comp_pos) row = ATTACK + --st.comp_pos;
    else return 0;
    const uint8_t* t = wii_translate(table + 2 * WII_AX_SAMPLES * row, 2 * WII_AX_SAMPLES);
    if (!t) return fail(err, n, "AX compressor table 0x%08X row %u not in RAM", table, row);
    wii_ax_stats.limited++;
    for (unsigned i = 0; i < WII_AX_SAMPLES; i++) { const uint32_t c = g16(t + 2 * i); l[i] = scale(l[i], c); r[i] = scale(r[i], c); }
    return 0;
}

static int cmd_output(uint16_t vol, uint32_t surround, uint32_t lr, char* err, size_t n)
{
    uint8_t *s = wii_translate(surround, 4 * WII_AX_SAMPLES), *o = wii_translate(lr, 4 * WII_AX_SAMPLES);
    if (!s || !o) return fail(err, n, "AX OUTPUT buffers 0x%08X / 0x%08X not in RAM", surround, lr);
    static int16_t out[2 * WII_AX_SAMPLES];
    const uint32_t from = st.main_vol;
    st.main_vol = vol;
    uint32_t peak = wii_ax_stats.peak;
    const int same = from == vol, unity = same && vol == UNITY;
    if (!bus_used[AX_S]) memset(s, 0, 4 * WII_AX_SAMPLES);
    else for (unsigned i = 0; i < WII_AX_SAMPLES; i++) p32(s + 4 * i, (uint32_t)wii_ax_bus[AX_S][i]);
    for (unsigned i = 0; i < WII_AX_SAMPLES; i++) {
        const uint32_t v = same ? vol : ramp(from, vol, i);
        for (unsigned c = 0; c < 2; c++) {
            const int32_t x = unity ? wii_ax_bus[c][i] : scale(wii_ax_bus[c][i], v), y = clamp16s(x);
            const uint32_t a = (uint32_t)(y < 0 ? -y : y);
            wii_ax_stats.clipped += x != y;
            if (a > peak) peak = a;
            out[2 * i + c] = (int16_t)y;
        }
        p16(o + 4 * i, (uint16_t)out[2 * i + 1]); p16(o + 4 * i + 2, (uint16_t)out[2 * i]);   /* AI block: right, left */
    }
    wii_ax_stats.peak = peak;
    if (wii_ax_sink) wii_ax_sink(out, WII_AX_SAMPLES);
    return 0;
}

/* argument words after each opcode, as in the game's list (wii_ax.h); -1 = not modelled */
static int arg_words(uint16_t op)
{
    switch (op) {
    case 0x00: case 0x01: case 0x04: return 2;
    case 0x05: case 0x06: case 0x07: return 5;
    case 0x0A: return 4;
    case 0x0B: return 5;
    case 0x0D: return 8;
    case 0x0E: return 0;
    default: return -1;
    }
}

int wii_ax_process_list(uint32_t addr, uint32_t size, char* err, size_t n)
{
    const uint8_t* l = wii_translate(addr, size);
    if (!l) return fail(err, n, "AX command list 0x%08X (+0x%X) not in RAM", addr, size);
    uint32_t o = 0;
    for (;;) {
        if (o + 2 > size) return fail(err, n, "AX command list 0x%08X: no END within 0x%X bytes", addr, size);
        const uint16_t op = g16(l + o);
        const int w = arg_words(op);
        if (w < 0) return fail(err, n, "AX command 0x%X at list offset 0x%X not modelled", op, o);
        if (o + 2 + 2u * (unsigned)w > size) return fail(err, n, "AX command 0x%X at list offset 0x%X runs past the list", op, o);
        const uint8_t* a = l + o + 2;
        int r = 0;
        if (op == 0x04) r = process_pbs(g32(a), err, n);
        else if (wii_ax_mix_on) switch (op) {
            case 0x00: r = cmd_setup(g32(a), err, n); break;
            case 0x01: r = cmd_add_to_lr(g32(a), err, n); break;
            case 0x05: case 0x06: case 0x07: r = cmd_mix_aux(op - 5, g16(a), g32(a + 2), g32(a + 6), err, n); break;
            case 0x0A: r = cmd_compressor(g16(a), g16(a + 2), g32(a + 4), err, n); break;
            case 0x0B: r = cmd_output(g16(a), g32(a + 2), g32(a + 6), err, n); break;
            default: break;                                         /* 0D: remote speaker, not modelled */
        }
        if (r) return -1;
        o += 2 + 2u * (unsigned)w;
        if (op == 0x0E) break;
    }
    wii_ax_stats.lists++;
    return 0;
}
