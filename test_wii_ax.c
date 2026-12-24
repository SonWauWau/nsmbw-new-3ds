/* Tests the AX stand-in (wii_ax.c) on synthetic PBs and lists: address advance with the sample-rate ratio, ADPCM
 * frame headers and predictor, end/loop handling, mixing, AUX exchange, limiter, output block, the list parser and
 * its refusals; random voices against a plain one-sample-at-a-time model written separately here. Compared against
 * the rules written in wii_ax.h (the game's code + Dolphin's AX HLE as I remember it), not against hardware. */
#include "wii_ax.h"
#include "wii_mem.h"
#include <stdio.h>
#include <string.h>

static uint8_t m1[WII_MEM1_MAP_SIZE], m2[64u << 20];
static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

enum { PB = 0x80200000u, PB2 = 0x80200140u, DATA = 0x00300000u /* physical */, LIST = 0x80210000u, SETUP = 0x80220000u };

static void st32hl(uint32_t a, uint32_t v) { wii_store_u16(a, (uint16_t)(v >> 16)); wii_store_u16(a + 2, (uint16_t)v); }
static uint32_t ld32hl(uint32_t a) { return (uint32_t)wii_load_u16(a) << 16 | wii_load_u16(a + 2); }

static void pb_init(uint32_t pb, uint16_t fmt, uint32_t cur, uint32_t end, uint32_t loop, int looping, uint32_t ratio)
{
    for (uint32_t i = 0; i < AXPB_SIZE; i += 4) wii_store_u32(pb + i, 0);
    wii_store_u16(pb + AXPB_RUNNING, 1);
    wii_store_u16(pb + AXPB_FORMAT, fmt);
    wii_store_u16(pb + AXPB_LOOPING, (uint16_t)looping);
    st32hl(pb + AXPB_CUR_ADDR, cur); st32hl(pb + AXPB_END_ADDR, end); st32hl(pb + AXPB_LOOP_ADDR, loop);
    st32hl(pb + AXPB_RATIO, ratio);
}

/* ADPCM frames at DATA: header ps, then 7 bytes = 14 nibbles all equal to nib */
static void adpcm_frames(int frames, uint8_t ps, int nib)
{
    for (int f = 0; f < frames; f++) {
        wii_store_u8(0x80000000u | (DATA + 8u * f), ps);
        for (int i = 1; i < 8; i++) wii_store_u8(0x80000000u | (DATA + 8u * f + i), (uint8_t)((nib & 15) << 4 | (nib & 15)));
    }
}

/* ---- mixing: known voices through a whole command list ---- */
enum { SEND = 0x80230000u, RET = 0x80232000u, SURR = 0x80234000u, OUT = 0x80235000u, TABLE = 0x80236000u, PCM = 0x00310000u };
static int16_t sunk[4][2 * 96];
static int nsunk;
static void sink(const int16_t* lr, unsigned n) { if (nsunk < 4 && n == 96) memcpy(sunk[nsunk], lr, sizeof sunk[0]); nsunk++; }
static uint32_t lp;
static void w16(uint16_t v) { wii_store_u16(lp, v); lp += 2; }
static void w32(uint32_t v) { w16((uint16_t)(v >> 16)); w16((uint16_t)v); }
static void build_list(uint32_t pb, uint16_t auxvol, uint16_t thr, uint16_t vol)
{
    lp = LIST;
    w16(0); w32(SETUP); w16(1); w32(SURR); w16(4); w32(pb);
    for (int a = 0; a < 3; a++) { w16((uint16_t)(5 + a)); w16(auxvol); w32(SEND + 0x480u * a); w32(RET + 0x480u * a); }
    w16(0x0A); w16(thr); w16(10); w32(TABLE);
    w16(0x0D); for (int i = 0; i < 8; i++) w16(0x8037);
    w16(0x0B); w16(vol); w32(SURR); w32(OUT); w16(0x0E);
}
static void clear(uint32_t a, uint32_t n) { for (uint32_t i = 0; i < n; i += 4) wii_store_u32(a + i, 0); }
static int32_t s32(uint32_t a) { return (int32_t)wii_load_u32(a); }
static void pcm_voice(uint32_t pb, int16_t level, uint32_t ctl)   /* constant input, already filled filter window */
{
    for (unsigned i = 0; i < 400; i++) wii_store_u16(0x80000000u | (PCM + 2 * i), (uint16_t)level);
    pb_init(pb, AX_FMT_PCM16, PCM / 2, PCM / 2 + 399, PCM / 2, 1, 0x10000);
    for (int i = 0; i < 4; i++) wii_store_u16(pb + AXPB_LAST_SAMPLES + 2 * i, (uint16_t)level);
    wii_store_u16(pb + AXPB_SRC_TYPE, AX_SRC_LINEAR);
    wii_store_u16(pb + AXPB_VOL, 0x8000);
    st32hl(pb + AXPB_MIXER_CONTROL, ctl);
}
static void test_mix(char* err, size_t n)
{
    wii_ax_sink = sink;
    wii_ax_reset();
    clear(SETUP, 72); clear(SEND, 0x2000); clear(RET, 0x2000); clear(SURR, 384); clear(OUT, 384);
    for (unsigned k = 0; k < 21; k++) for (unsigned i = 0; i < 96; i++) wii_store_u16(TABLE + 192 * k + 2 * i, (uint16_t)(0x1000 + 0x100 * k));

    /* a. each control bit reaches its bus and no other one: the bit list of the game's SetMix (80264400) */
    static const struct { int pair; uint32_t on, ramp; } bit[12] = { { 0, 1, 5 }, { 1, 2, 6 }, { 2, 0x10000, 0x50000 }, { 3, 0x20000, 0x60000 },
        { 4, 0x200000, 0xA00000 }, { 5, 0x400000, 0xC00000 }, { 6, 0x4000000, 0x14000000 }, { 7, 0x8000000, 0x18000000 },
        { 8, 8, 24 }, { 9, 0x80000, 0x180000 }, { 10, 0x1000000, 0x3000000 }, { 11, 0x20000000, 0x60000000 } };
    for (int k = 0; k < 12; k++) {
        pcm_voice(PB, 10000, bit[k].ramp);
        clear(SURR, 384);
        for (int j = 0; j < 12; j++) { wii_store_u16(PB + AXPB_MIXER + 4 * j, 0x4000); wii_store_u16(PB + AXPB_MIXER + 4 * j + 2, (uint16_t)-16); }
        build_list(PB, 0x8000, 0x8000, 0x8000);
        CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0);
        for (int j = 0; j < 12; j++) {
            CHECK((wii_ax_bus[j][0] != 0) == (j == bit[k].pair));
            CHECK(wii_load_u16(PB + AXPB_MIXER + 4 * j) == (j == bit[k].pair ? 0x4000 - 16 * 96 : 0x4000));   /* only its volume ramps */
        }
        CHECK(wii_ax_bus[k][0] == 5000 && wii_ax_bus[k][95] == (10000 * (0x4000 - 16 * 95)) >> 15);
        CHECK((int16_t)wii_load_u16(PB + AXPB_DPOP + 2 * k) == wii_ax_bus[k][95]);
        clear(SURR, 384);
        pcm_voice(PB, 10000, bit[k].on);                        /* same without the ramp bit: the step is ignored */
        wii_store_u16(PB + AXPB_MIXER + 4 * k, 0x4000); wii_store_u16(PB + AXPB_MIXER + 4 * k + 2, (uint16_t)-16);
        CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0 && wii_ax_bus[k][95] == 5000 && wii_load_u16(PB + AXPB_MIXER + 4 * k) == 0x4000);
    }
    clear(SURR, 384);

    /* b. output: left to the sink's first sample, the AI block holds right, left (big-endian); two voices add up */
    pcm_voice(PB, 1000, 3); wii_store_u16(PB + AXPB_MIXER, 0x8000); wii_store_u16(PB + AXPB_MIXER + 4, 0x2000);
    pcm_voice(PB2, 1000, 1); wii_store_u16(PB2 + AXPB_MIXER, 0x4000); st32hl(PB + AXPB_NEXT, PB2);
    wii_store_u16(PB2 + AXPB_VOL, 0x4000);
    nsunk = 0; build_list(PB, 0x8000, 0x8000, 0x8000);
    CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0 && nsunk == 1);
    CHECK(sunk[0][0] == 1250 && sunk[0][1] == 250 && sunk[0][190] == 1250 && sunk[0][191] == 250);
    CHECK(wii_load_u16(OUT) == 250 && wii_load_u16(OUT + 2) == 1250 && wii_load_u16(OUT + 380) == 250);
    /* master volume ramps from the last one (0x8000) to the new one, then stays */
    build_list(PB, 0x8000, 0x8000, 0x4000); nsunk = 0;
    CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0 && sunk[0][0] > 1230 && sunk[0][0] < 1250 && sunk[0][190] == 625);
    nsunk = 0; CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0 && sunk[0][0] == 625);
    build_list(PB, 0x8000, 0x8000, 0x8000); CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0);
    st32hl(PB + AXPB_NEXT, 0);

    /* c. SETUP: fade of cut voices, in the order L R S, AUXA L R S...; ADD_TO_LR: last surround goes to both sides */
    wii_store_u16(PB + AXPB_RUNNING, 0); clear(SURR, 384);
    wii_store_u32(SETUP, 9600); wii_store_u16(SETUP + 4, (uint16_t)-100);          /* L */
    wii_store_u32(SETUP + 12, 960); wii_store_u16(SETUP + 16, (uint16_t)-10);      /* S */
    wii_store_u32(SETUP + 18, 96); wii_store_u16(SETUP + 22, (uint16_t)-1);        /* AUXA L */
    nsunk = 0; CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0);
    CHECK(sunk[0][0] == 9600 && sunk[0][190] == 100 && sunk[0][1] == 0);
    CHECK(s32(SURR) == 960 && s32(SURR + 380) == 10 && s32(SEND) == 96 && s32(SEND + 4) == 95 && s32(SEND + 384) == 0);
    clear(SETUP, 72);
    nsunk = 0; CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0 && sunk[0][0] == 960 && sunk[0][1] == 960 && s32(SURR) == 0);
    clear(SURR, 384);

    /* d. AUX: the bus is sent as L, R, S blocks of 96; what the game returns is added to L, R, S at the AUX volume */
    pcm_voice(PB, 8000, 0x00010000u); wii_store_u16(PB + AXPB_MIXER + 8, 0x8000);
    wii_store_u32(RET + 0x480 + 384, 6000); wii_store_u32(RET + 0x480 + 768 + 4, 500);   /* AUXB return: R[0], S[1] */
    nsunk = 0; CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0);
    CHECK(s32(SEND) == 8000 && s32(SEND + 380) == 8000 && s32(SEND + 384) == 0 && s32(SEND + 0x480) == 0);
    CHECK(sunk[0][0] == 0 && sunk[0][1] == 6000 && sunk[0][3] == 0 && s32(SURR + 4) == 500);
    build_list(PB, 0x4000, 0x8000, 0x8000);
    CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0);
    nsunk = 0; CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0 && sunk[0][1] == 3000);
    build_list(PB, 0x8000, 0x8000, 0x8000); CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0);
    clear(RET, 0x2000); clear(SURR, 384);

    /* e. limiter: over the threshold -> attack ramp 0, then attack ramp 10 while still over, then release 9..0, then off */
    pcm_voice(PB, 20000, 1); wii_store_u16(PB + AXPB_MIXER, 0x8000);
    build_list(PB, 0x8000, 15000, 0x8000);
    nsunk = 0; CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0 && sunk[0][0] == (20000 * 0x1000) >> 15);
    nsunk = 0; CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0 && sunk[0][0] == (20000 * 0x1A00) >> 15);
    wii_store_u16(PB + AXPB_MIXER, 0x4000);                     /* 10000: under it */
    for (int k = 9; k >= 0; k--) { nsunk = 0; CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0 && sunk[0][0] == (10000 * (0x1000 + 0x100 * (11 + k))) >> 15); }
    nsunk = 0; CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0 && sunk[0][0] == 10000);

    /* f. three full-scale voices: cut at 16 bit, counted; mixing off: no sink call, addresses still move */
    build_list(PB, 0x8000, 0xFFFF, 0x8000);
    pcm_voice(PB, 30000, 1); wii_store_u16(PB + AXPB_MIXER, 0x8000);
    pcm_voice(PB2, 30000, 1); wii_store_u16(PB2 + AXPB_MIXER, 0x8000); st32hl(PB + AXPB_NEXT, PB2);
    const uint64_t clip = wii_ax_stats.clipped;
    nsunk = 0; CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0 && sunk[0][0] == 32767 && wii_ax_stats.clipped == clip + 96 && wii_ax_stats.peak == 32767);
    const uint32_t at = ld32hl(PB + AXPB_CUR_ADDR);
    wii_ax_mix_on = 0; nsunk = 0;
    CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0 && nsunk == 0 && ld32hl(PB + AXPB_CUR_ADDR) == at + 96);
    wii_ax_mix_on = 1;
    st32hl(PB + AXPB_NEXT, 0);

    /* g. filters: the game's low-pass pair (a0 + b0 = 0x7FFF) settles at its input; biquad 1.0 in 2.14 passes through */
    pcm_voice(PB, 12000, 1); wii_store_u16(PB + AXPB_MIXER, 0x8000);
    wii_store_u16(PB + AXPB_LPF, 1); wii_store_u16(PB + AXPB_LPF + 4, 0x2000); wii_store_u16(PB + AXPB_LPF + 6, 0x5FFF);
    nsunk = 0; CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0);
    CHECK(sunk[0][0] == 3000 && sunk[0][2] > 5000 && sunk[0][2] < 5300 && sunk[0][190] > 11900 && sunk[0][190] <= 12000);
    CHECK((int16_t)wii_load_u16(PB + AXPB_LPF + 2) == sunk[0][190]);
    pcm_voice(PB, 12000, 1); wii_store_u16(PB + AXPB_MIXER, 0x8000);
    wii_store_u16(PB + AXPB_BIQUAD, 1); wii_store_u16(PB + AXPB_BIQUAD + 10, 0x2000); wii_store_u16(PB + AXPB_BIQUAD + 12, 0x2000);
    nsunk = 0; CHECK(wii_ax_process_list(LIST, 0x80, err, n) == 0 && sunk[0][0] == 6000 && sunk[0][2] == 12000 && sunk[0][190] == 12000);
    CHECK(wii_load_u16(PB + AXPB_BIQUAD + 2) == 12000 && wii_load_u16(PB + AXPB_BIQUAD + 6) == 12000);
    wii_ax_sink = 0;
}

/* ---- random voices against a plain model: one input sample at a time, as in the first wii_ax.c ---- */
static uint32_t rs = 12345;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
typedef struct { uint32_t cur, end, loop; int run, looping, stream, fmt, ps, lps, ly1, ly2, y1, y2, c[16]; } M;
static int model_next(M* v)
{
    int s;
    if (!v->run) return 0;
    if (v->fmt == AX_FMT_ADPCM) {
        if (v->cur % 16 == 0) { v->ps = wii_load_u8(0x80000000u | v->cur / 2); v->cur += 2; }
        const int b = wii_load_u8(0x80000000u | v->cur / 2);
        int nib = v->cur % 2 ? b % 16 : b / 16;
        if (nib > 7) nib -= 16;
        long long t = (long long)nib * (1 << (v->ps % 16)) * 2048 + (long long)v->c[v->ps / 16 % 8 * 2] * v->y1 + (long long)v->c[v->ps / 16 % 8 * 2 + 1] * v->y2 + 1024;
        t >>= 11;
        s = t > 32767 ? 32767 : t < -32768 ? -32768 : (int)t;
        v->y2 = v->y1; v->y1 = s;
    } else if (v->fmt == AX_FMT_PCM16) s = (int16_t)wii_load_u16(0x80000000u | v->cur * 2);
    else s = (int8_t)wii_load_u8(0x80000000u | v->cur) * 256;
    if (v->cur++ == v->end) {
        v->cur = v->loop;
        if (!v->looping) v->run = 0;
        else { v->ps = v->lps; if (!v->stream) { v->y1 = v->ly1; v->y2 = v->ly2; } }
    }
    return s;
}
static void test_random(char* err, size_t n)
{
    int bad_s = 0, bad_st = 0, loops = 0, ends = 0;
    for (unsigned i = 0; i < 0x4000; i++) wii_store_u8(0x80000000u | (PCM + i), (uint8_t)rnd());
    for (unsigned i = 0; i < 0x4000; i += 8) wii_store_u8(0x80000000u | (PCM + i), (uint8_t)((rnd() % 8) << 4 | rnd() % 13));   /* frame headers */
    for (int t = 0; t < 3000; t++) {
        M m;
        memset(&m, 0, sizeof m);
        static const int F[3] = { AX_FMT_ADPCM, AX_FMT_PCM16, AX_FMT_PCM8 };
        m.fmt = F[rnd() % 4 % 3];
        const uint32_t unit = m.fmt == AX_FMT_ADPCM ? PCM * 2 : m.fmt == AX_FMT_PCM16 ? PCM / 2 : PCM;
        m.cur = unit + rnd() % 600; m.end = m.cur + 4 + rnd() % 500; m.loop = unit + rnd() % 600;
        if (m.fmt == AX_FMT_ADPCM) { if (m.cur % 16 == 1) m.cur++; if (m.end % 16 < 2) m.end += 2; if (m.loop % 16 == 1) m.loop++; }
        if (m.loop > m.end) m.loop = m.cur;
        m.run = 1; m.looping = rnd() % 3 != 0; m.stream = rnd() % 2;
        m.ps = (int)((rnd() % 8) << 4 | rnd() % 13); m.lps = (int)((rnd() % 8) << 4 | rnd() % 13);
        m.ly1 = (int16_t)rnd(); m.ly2 = (int16_t)rnd(); m.y1 = (int16_t)rnd(); m.y2 = (int16_t)rnd();
        for (int i = 0; i < 16; i++) m.c[i] = (int16_t)(rnd() % 4096) - 2048;
        static const uint32_t R[6] = { 0x10000, 0x8000, 0x1706B, 0x5555, 0x40000, 0xFFFF };
        const uint32_t ratio = rnd() % 2 ? R[rnd() % 6] : rnd() % 0x60000;
        uint32_t frac = rnd() % 3 ? rnd() & 0xFFFF : 0;
        const int src = rnd() % 5 == 0 ? AX_SRC_NONE : rnd() % 2;
        int w[4];
        pb_init(PB, (uint16_t)m.fmt, m.cur, m.end, m.loop, m.looping, ratio);
        for (int i = 0; i < 4; i++) wii_store_u16(PB + AXPB_LAST_SAMPLES + 2 * i, (uint16_t)(w[i] = (int16_t)rnd()));
        for (int i = 0; i < 16; i++) wii_store_u16(PB + AXPB_COEFS + 2 * i, (uint16_t)m.c[i]);
        wii_store_u16(PB + AXPB_SRC_TYPE, (uint16_t)src); wii_store_u16(PB + AXPB_IS_STREAM, (uint16_t)m.stream);
        wii_store_u16(PB + AXPB_PRED_SCALE, (uint16_t)m.ps); wii_store_u16(PB + AXPB_LOOP_PRED_SCALE, (uint16_t)m.lps);
        wii_store_u16(PB + AXPB_YN1, (uint16_t)m.y1); wii_store_u16(PB + AXPB_YN2, (uint16_t)m.y2);
        wii_store_u16(PB + AXPB_LOOP_YN1, (uint16_t)m.ly1); wii_store_u16(PB + AXPB_LOOP_YN2, (uint16_t)m.ly2);
        wii_store_u16(PB + AXPB_FRAC, (uint16_t)frac);
        wii_store_u16(PB + AXPB_VOL, 0x8000); st32hl(PB + AXPB_MIXER_CONTROL, 1); wii_store_u16(PB + AXPB_MIXER, 0x8000);
        for (int f = 0; f < 3; f++) {                               /* three frames in a row: the saved state matters */
            const int was = m.run;
            memset(wii_ax_bus[AX_L], 0, sizeof wii_ax_bus[0]);
            if (wii_ax_run_voice(PB, 96, err, n)) { bad_st++; printf("random voice %d: %s\n", t, err); break; }
            for (int i = 0; was && i < 96; i++) {
                int want;
                if (src == AX_SRC_NONE) { want = model_next(&m); w[0] = w[1]; w[1] = w[2]; w[2] = w[3]; w[3] = want; }
                else {
                    for (frac += ratio; frac >= 0x10000; frac -= 0x10000) { w[0] = w[1]; w[1] = w[2]; w[2] = w[3]; w[3] = model_next(&m); }
                    want = w[0] + (int)(((long long)(w[1] - w[0]) * (frac / 2)) >> 15);
                }
                bad_s += want != wii_ax_bus[AX_L][i];
            }
            loops += m.looping; ends += was && !m.run;
            bad_st += (wii_load_u16(PB + AXPB_RUNNING) != 0) != m.run || ld32hl(PB + AXPB_CUR_ADDR) != m.cur;
            if (m.run) {
                bad_st += wii_load_u16(PB + AXPB_PRED_SCALE) != m.ps;
                bad_st += m.fmt == AX_FMT_ADPCM && ((int16_t)wii_load_u16(PB + AXPB_YN1) != m.y1 || (int16_t)wii_load_u16(PB + AXPB_YN2) != m.y2);
                bad_st += src != AX_SRC_NONE && wii_load_u16(PB + AXPB_FRAC) != frac;
                for (int i = 0; i < 4; i++) bad_st += (int16_t)wii_load_u16(PB + AXPB_LAST_SAMPLES + 2 * i) != w[i];
            }
        }
    }
    if (bad_s || bad_st) printf("random voices: %d samples and %d states differ\n", bad_s, bad_st);
    CHECK(bad_s == 0); CHECK(bad_st == 0); CHECK(ends > 300 && loops > 300);
}

int main(void)
{
    char err[160];
    wii_mem_init(m1, m2);
    const uint32_t N0 = DATA * 2;                                  /* nibble address of the first frame header */

    /* 1. ratio 1.0, one 3 ms frame = 96 samples: 6 whole frames (96 nibbles) + header + 12 = start + 110 */
    adpcm_frames(40, 0x00, 3);
    pb_init(PB, AX_FMT_ADPCM, N0, N0 + 16 * 40 - 1, N0, 0, 0x10000);
    for (int ms = 0; ms < 3; ms++) CHECK(wii_ax_run_voice(PB, 32, err, sizeof err) == 0);
    CHECK(ld32hl(PB + AXPB_CUR_ADDR) == N0 + 110);
    CHECK(wii_load_u16(PB + AXPB_RUNNING) == 1);
    CHECK((int16_t)wii_load_u16(PB + AXPB_YN1) == 3 && (int16_t)wii_load_u16(PB + AXPB_YN2) == 3);   /* scale 1, coef 0 */
    CHECK((int16_t)wii_load_u16(PB + AXPB_LAST_SAMPLES + 6) == 3 && wii_load_u16(PB + AXPB_FRAC) == 0);

    /* 2. ratio 0.5: 48 input samples per 96 output = 3 frames + header + 6 */
    pb_init(PB, AX_FMT_ADPCM, N0, N0 + 16 * 40 - 1, N0, 0, 0x8000);
    CHECK(wii_ax_run_voice(PB, 96, err, sizeof err) == 0 && ld32hl(PB + AXPB_CUR_ADDR) == N0 + 3 * 16 + 2 + 6);
    /* odd ratio keeps its fraction: 0x0.C000 x 3 = 2 samples + frac 0x4000 */
    pb_init(PB, AX_FMT_ADPCM, N0, N0 + 16 * 40 - 1, N0, 0, 0xC000);
    CHECK(wii_ax_run_voice(PB, 3, err, sizeof err) == 0 && ld32hl(PB + AXPB_CUR_ADDR) == N0 + 2 + 2 && wii_load_u16(PB + AXPB_FRAC) == 0x4000);

    /* 3. ADPCM predictor: coef pair 1 = (1.0, 0) via pred_scale 0x10 -> running sum; negative nibbles */
    adpcm_frames(2, 0x10, -2);
    pb_init(PB, AX_FMT_ADPCM, N0, N0 + 31, N0, 0, 0x10000);
    wii_store_u16(PB + AXPB_COEFS + 4, 2048);                      /* coef[2] = 1.0 in 5.11 */
    CHECK(wii_ax_run_voice(PB, 5, err, sizeof err) == 0 && (int16_t)wii_load_u16(PB + AXPB_YN1) == -10
          && (int16_t)wii_load_u16(PB + AXPB_YN2) == -8 && wii_load_u16(PB + AXPB_PRED_SCALE) == 0x10);

    /* 4. non-looping end: end sample is played, then running = 0 and the address is the LOOP address
     *    (the accelerator wraps there; NW4R's finish test is "current address inside its zero buffer",
     *    sub_80261E70: zero*2+2 <= cur < zero*2+2+512 for ADPCM, and points one-shot loops at it) */
    adpcm_frames(2, 0x00, 1);
    const uint32_t zero_nib = 0x003FC500u * 2 + 2;                  /* NW4R zero buffer 0x803FC500, as seen in RAM */
    pb_init(PB, AX_FMT_ADPCM, N0, N0 + 9, zero_nib, 0, 0x10000);    /* 8 samples: nibbles 2..9 */
    WiiAxStats before = wii_ax_stats;
    CHECK(wii_ax_run_voice(PB, 32, err, sizeof err) == 0);
    CHECK(wii_load_u16(PB + AXPB_RUNNING) == 0 && ld32hl(PB + AXPB_CUR_ADDR) == zero_nib);
    const uint32_t c = ld32hl(PB + AXPB_CUR_ADDR);
    CHECK(zero_nib <= c && c < zero_nib + 512);                     /* what NW4R checks */
    CHECK(wii_ax_stats.voices_ended == before.voices_ended + 1);
    CHECK(wii_ax_run_voice(PB, 32, err, sizeof err) == 0 && ld32hl(PB + AXPB_CUR_ADDR) == zero_nib);   /* stopped: untouched */
    /* the voice stops at its end even when the loop address is elsewhere: later samples are not played */
    pb_init(PB, AX_FMT_ADPCM, N0, N0 + 9, N0 + 16, 0, 0x10000);
    CHECK(wii_ax_run_voice(PB, 32, err, sizeof err) == 0 && ld32hl(PB + AXPB_CUR_ADDR) == N0 + 16
          && wii_load_u16(PB + AXPB_RUNNING) == 0);

    /* 5. looping: back to the loop address; a non-stream takes the loop history, a stream keeps its own; both take the
     *    loop predictor/scale (the wrap lands behind the frame header, so nothing else would load it) */
    pb_init(PB, AX_FMT_ADPCM, N0, N0 + 9, N0 + 16, 1, 0x10000);
    wii_store_u16(PB + AXPB_LOOP_PRED_SCALE, 0x00); wii_store_u16(PB + AXPB_LOOP_YN1, 77); wii_store_u16(PB + AXPB_LOOP_YN2, 66);
    CHECK(wii_ax_run_voice(PB, 8, err, sizeof err) == 0 && ld32hl(PB + AXPB_CUR_ADDR) == N0 + 16 && wii_load_u16(PB + AXPB_RUNNING) == 1);
    CHECK(wii_load_u16(PB + AXPB_YN1) == 77 && wii_load_u16(PB + AXPB_YN2) == 66);
    pb_init(PB, AX_FMT_ADPCM, N0, N0 + 9, N0 + 16, 1, 0x10000);
    wii_store_u16(PB + AXPB_IS_STREAM, 1); wii_store_u16(PB + AXPB_LOOP_YN1, 77); wii_store_u16(PB + AXPB_LOOP_PRED_SCALE, 0x02);
    { char e2[8]; pb_init(PB2, AX_FMT_ADPCM, N0, N0 + 9, N0 + 18, 1, 0x10000); wii_store_u16(PB2 + AXPB_IS_STREAM, 1);
      wii_store_u16(PB2 + AXPB_LOOP_PRED_SCALE, 0x02);
      CHECK(wii_ax_run_voice(PB2, 9, e2, sizeof e2) == 0 && wii_load_u16(PB2 + AXPB_PRED_SCALE) == 2 && (int16_t)wii_load_u16(PB2 + AXPB_YN1) == 4); }
    CHECK(wii_ax_run_voice(PB, 8, err, sizeof err) == 0 && ld32hl(PB + AXPB_CUR_ADDR) == N0 + 16 && wii_load_u16(PB + AXPB_YN1) == 1);
    CHECK(wii_ax_run_voice(PB, 3, err, sizeof err) == 0 && ld32hl(PB + AXPB_CUR_ADDR) == N0 + 16 + 2 + 3);   /* header of the loop frame */

    /* 6. PCM16 / PCM8 address units */
    wii_store_u16(0x80000000u | DATA, 0x1234); wii_store_u16(0x80000000u | (DATA + 2), 0x8000);
    pb_init(PB, AX_FMT_PCM16, DATA / 2, DATA / 2 + 1000, 0, 0, 0x10000);
    CHECK(wii_ax_run_voice(PB, 2, err, sizeof err) == 0 && ld32hl(PB + AXPB_CUR_ADDR) == DATA / 2 + 2
          && (int16_t)wii_load_u16(PB + AXPB_LAST_SAMPLES + 4) == 0x1234 && (int16_t)wii_load_u16(PB + AXPB_LAST_SAMPLES + 6) == -32768);
    pb_init(PB, AX_FMT_PCM8, DATA, DATA + 1000, 0, 0, 0x20000);
    CHECK(wii_ax_run_voice(PB, 2, err, sizeof err) == 0 && ld32hl(PB + AXPB_CUR_ADDR) == DATA + 4);

    /* 7. volume envelope: vol += delta per output sample (u16 wrap) */
    pb_init(PB, AX_FMT_PCM16, DATA / 2, DATA / 2 + 1000, 0, 0, 0x10000);
    wii_store_u16(PB + AXPB_VOL, 1000); wii_store_u16(PB + AXPB_VOL_DELTA, (uint16_t)-3);
    CHECK(wii_ax_run_voice(PB, 96, err, sizeof err) == 0 && wii_load_u16(PB + AXPB_VOL) == 1000 - 3 * 96);

    /* 8. refusals: unknown format, sample outside RAM */
    pb_init(PB, 0x05, DATA, DATA + 10, 0, 0, 0x10000);
    CHECK(wii_ax_run_voice(PB, 1, err, sizeof err) == -1 && strstr(err, "format 0x5"));
    pb_init(PB, AX_FMT_ADPCM, 0x0C000000u * 2, 0x0C000000u * 2 + 100, 0, 0, 0x10000);
    CHECK(wii_ax_run_voice(PB, 1, err, sizeof err) == -1 && strstr(err, "not in RAM"));

    /* 9. command list as the game builds it: SETUP, ADD_TO_LR, PROCESS, AUX A/B/C, 0A, WM_OUTPUT, OUTPUT, END */
    adpcm_frames(40, 0x00, 1);
    pb_init(PB, AX_FMT_ADPCM, N0, N0 + 16 * 40 - 1, N0, 0, 0x10000);
    pb_init(PB2, AX_FMT_ADPCM, N0, N0 + 16 * 40 - 1, N0, 0, 0x8000);
    st32hl(PB + AXPB_NEXT, PB2);
    wii_store_u16(PB2 + AXPB_RUNNING, 0);
    /* the last volume pair and the delay switch (+0x40..+0x44) are not update counts: nothing may be written from them */
    wii_store_u16(PB2 + 0x40, 1); wii_store_u16(PB2 + 0x42, 1); wii_store_u16(PB2 + 0x44, 1);
    st32hl(PB2 + 0x46, SETUP); wii_store_u32(SETUP, (AXPB_RUNNING / 2) << 16 | 1);
    static const uint16_t list[] = { 0x0000, 0x8022, 0x0000, 0x0001, 0x8037, 0xC580, 0x0004, 0x8020, 0x0000,
        0x0005, 0x8000, 0x8037, 0x9320, 0x8037, 0x9920, 0x0006, 0x8000, 0x8037, 0xA520, 0x8037, 0xAB20,
        0x0007, 0x8000, 0x8037, 0xB5A0, 0x8037, 0xBA20, 0x000A, 0x8000, 0x000A, 0x8032, 0xE440,
        0x000D, 0x8037, 0xC100, 0x8037, 0xC268, 0x8037, 0xC3D0, 0x8037, 0xC538,
        0x000B, 0x8000, 0x8037, 0xC580, 0x8037, 0xCA00, 0x000E };
    for (unsigned i = 0; i < sizeof list / 2; i++) wii_store_u16(LIST + 2 * i, list[i]);
    before = wii_ax_stats;
    CHECK(wii_ax_process_list(LIST, 0x80, err, sizeof err) == 0);
    CHECK(wii_ax_stats.lists == before.lists + 1 && wii_ax_stats.pbs == before.pbs + 2 && wii_ax_stats.voice_frames == before.voice_frames + 1);
    CHECK(ld32hl(PB + AXPB_CUR_ADDR) == N0 + 110 && wii_load_u16(PB2 + AXPB_RUNNING) == 0 && ld32hl(PB2 + AXPB_CUR_ADDR) == N0);
    test_mix(err, sizeof err);
    test_random(err, sizeof err);
    pb_init(PB, AX_FMT_ADPCM, N0, N0 + 16 * 40 - 1, N0, 0, 0x10000);
    pb_init(PB2, AX_FMT_ADPCM, N0, N0 + 16 * 40 - 1, N0, 0, 0x8000);
    st32hl(PB + AXPB_NEXT, PB2);
    for (unsigned i = 0; i < sizeof list / 2; i++) wii_store_u16(LIST + 2 * i, list[i]);

    /* 10. list refusals */
    wii_store_u16(LIST + 18, 0x0003);                              /* unknown opcode where AUX A was */
    CHECK(wii_ax_process_list(LIST, 0x80, err, sizeof err) == -1 && strstr(err, "command 0x3"));
    for (unsigned i = 0; i < 64; i++) wii_store_u16(LIST + 2 * i, 0x0001);
    CHECK(wii_ax_process_list(LIST, 0x80, err, sizeof err) == -1 && strstr(err, "past the list"));
    for (unsigned i = 0; i < 64; i++) wii_store_u16(LIST + 2 * i, 0x0001);
    wii_store_u16(LIST + 0x7E, 0);
    CHECK(wii_ax_process_list(LIST, 0x7E, err, sizeof err) == -1 && strstr(err, "no END"));     /* 21 whole commands, no END */
    wii_store_u16(LIST, 0x0004); st32hl(LIST + 2, PB); wii_store_u16(LIST + 6, 0x000E);
    st32hl(PB2 + AXPB_NEXT, PB);                                    /* cycle PB -> PB2 -> PB */
    CHECK(wii_ax_process_list(LIST, 0x80, err, sizeof err) == -1 && strstr(err, "cycle"));
    st32hl(PB2 + AXPB_NEXT, 0x8C000000u);                           /* next PB outside RAM (MMIO range) */
    CHECK(wii_ax_process_list(LIST, 0x80, err, sizeof err) == -1 && strstr(err, "not in RAM"));
    CHECK(wii_ax_process_list(0xCC000000u, 0x80, err, sizeof err) == -1);

    printf("wii_ax: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
