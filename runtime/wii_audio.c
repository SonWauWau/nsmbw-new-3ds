/* wii_audio.c - see wii_audio.h */
#include "wii_audio.h"
#include <stdio.h>
#include <string.h>

#define MASK (WII_AUDIO_RING - 1)
enum { FADE = 64 };
WiiAudioStats wii_audio_stats;
unsigned wii_audio_prebuffer = 2048;
static int16_t ring[WII_AUDIO_RING][2];
static uint32_t head, tail;             /* head: writer, tail: reader; free-running, published with release stores */
static int playing, started;            /* reader only */
static unsigned fade_in;                /* reader: samples left of the fade after a (re)start */
static int16_t last[2];                 /* reader: last sample played, faded out when the ring runs dry */
static FILE* wav;
static uint32_t wav_bytes;
static void want_reset(void);

void wii_audio_reset(void)
{
    head = tail = 0; playing = started = 0; fade_in = 0; last[0] = last[1] = 0;
    memset(&wii_audio_stats, 0, sizeof wii_audio_stats);
    wii_audio_stats_mark();
    want_reset();
}
void wii_audio_stats_mark(void) { wii_audio_stats.fill_min = WII_AUDIO_RING; wii_audio_stats.fill_max = 0; }
unsigned wii_audio_fill(void) { return __atomic_load_n(&head, __ATOMIC_ACQUIRE) - __atomic_load_n(&tail, __ATOMIC_ACQUIRE); }

void wii_audio_push(const int16_t* lr, unsigned n)
{
    if (wav) wav_bytes += 4 * (uint32_t)fwrite(lr, 4, n, wav);
    const uint32_t h = head, used = h - __atomic_load_n(&tail, __ATOMIC_ACQUIRE);
    if (used + n > WII_AUDIO_RING) { wii_audio_stats.dropped += n; return; }
    const unsigned first = WII_AUDIO_RING - (h & MASK);
    if (n <= first) memcpy(ring[h & MASK], lr, 4 * n);
    else { memcpy(ring[h & MASK], lr, 4 * first); memcpy(ring[0], lr + 2 * first, 4 * (n - first)); }
    wii_audio_stats.pushed += n;
    __atomic_store_n(&head, h + n, __ATOMIC_RELEASE);
}

unsigned wii_audio_pull(int16_t* lr, unsigned n)
{
    const uint32_t t = tail, have = __atomic_load_n(&head, __ATOMIC_ACQUIRE) - t;
    if (started && have < wii_audio_stats.fill_min) wii_audio_stats.fill_min = have;
    if (have > wii_audio_stats.fill_max) wii_audio_stats.fill_max = have;
    /* never more than the writer's reserve: it stops filling there, the sound would never start (found by the test) */
    const unsigned need = wii_audio_prebuffer < wii_audio_reserve ? wii_audio_prebuffer : wii_audio_reserve;
    if (!playing && have && have >= need) { playing = started = 1; fade_in = FADE; }
    unsigned k = 0;
    if (playing) {
        k = have < n ? have : n;
        const unsigned first = WII_AUDIO_RING - (t & MASK);
        if (k <= first) memcpy(lr, ring[t & MASK], 4 * k);
        else { memcpy(lr, ring[t & MASK], 4 * first); memcpy(lr + 2 * first, ring[0], 4 * (k - first)); }
        for (unsigned i = 0; fade_in && i < k; i++, fade_in--)
            for (int c = 0; c < 2; c++) lr[2 * i + c] = (int16_t)(lr[2 * i + c] * (int)(FADE - fade_in) / FADE);
        if (k) { last[0] = lr[2 * k - 2]; last[1] = lr[2 * k - 1]; }
        wii_audio_stats.pulled += k;
        __atomic_store_n(&tail, t + k, __ATOMIC_RELEASE);
    }
    if (k < n) {
        if (playing) { playing = 0; wii_audio_stats.gaps++; }
        if (started) wii_audio_stats.silence += n - k;
        for (unsigned i = k, f = FADE; i < n; i++) {
            if (f) f--;
            for (int c = 0; c < 2; c++) lr[2 * i + c] = (int16_t)(last[c] * (int)f / FADE);
        }
        last[0] = last[1] = 0;
    }
    return k;
}

enum { BLOCK = 96, EXTRA = 768, LOW_MIN = 1024, LOW_MAX = 13440 };       /* 32 samples = 1 ms */
#define MS 1000000ull
unsigned wii_audio_reserve = 3840;
static uint64_t w_last, w_longest, w_pull_t, w_next;                     /* writer side only */
static uint64_t w_pulled;
static void want_reset(void) { w_last = w_longest = w_pull_t = w_next = w_pulled = 0; wii_audio_reserve = 3840; }

int wii_audio_want(uint64_t now, uint64_t* later)
{
    const uint64_t dt = w_last ? now - w_last : 0;
    w_last = now;
    w_longest -= w_longest * (dt < 3000 * MS ? dt / 1000 : 3000000) / 3000000;       /* forget within ~3 s */
    if (dt > w_longest && dt < 400 * MS) w_longest = dt;
    uint64_t low = w_longest * 115 / 100 / 31250 + 512;
    if (low < LOW_MIN) low = LOW_MIN;
    if (low > LOW_MAX) low = LOW_MAX;
    wii_audio_reserve = (unsigned)low;

    *later = 0;
    const uint32_t t = __atomic_load_n(&tail, __ATOMIC_ACQUIRE);
    if (t != (uint32_t)w_pulled || !w_pull_t) { w_pulled = t; w_pull_t = now; }
    const unsigned fill = __atomic_load_n(&head, __ATOMIC_ACQUIRE) - t;   /* the mixer may be on its own thread (wii_axthread.h) */
    if (fill < low) return 2;
    if (fill < low + EXTRA) return 1;
    if (now - w_pull_t > 250 * MS) {                                     /* nobody reads: keep the game's 3 ms rhythm */
        if (now >= w_next) { w_next = now + 3 * MS; return 1; }
        *later = w_next - now;
        return 0;
    }
    *later = (uint64_t)(fill - (low + EXTRA) + BLOCK) * 31250;
    return 0;
}

static void wav_header(uint32_t bytes, unsigned rate)
{
    uint8_t h[44] = { 'R','I','F','F', 0,0,0,0, 'W','A','V','E','f','m','t',' ', 16,0,0,0, 1,0, 2,0, 0,0,0,0, 0,0,0,0, 4,0, 16,0, 'd','a','t','a' };
    const uint32_t v[4] = { bytes + 36, rate, rate * 4, bytes };
    static const uint8_t at[4] = { 4, 24, 28, 40 };
    for (int i = 0; i < 4; i++) for (int b = 0; b < 4; b++) h[at[i] + b] = (uint8_t)(v[i] >> (8 * b));
    fwrite(h, 1, 44, wav);
}
static unsigned wav_rate;
int wii_audio_wav_open(const char* path, unsigned rate)
{
    wav = fopen(path, "wb");
    if (!wav) return -1;
    wav_bytes = 0; wav_rate = rate;
    wav_header(0, rate);
    return 0;
}
void wii_audio_wav_close(void)
{
    if (!wav) return;
    rewind(wav); wav_header(wav_bytes, wav_rate);
    fclose(wav); wav = 0;
}
