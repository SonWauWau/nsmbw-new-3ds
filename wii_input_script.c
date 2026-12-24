/* wii_input_script.c - see wii_input_script.h */
#include "wii_input_script.h"
#include "wii_wpad.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Entry { uint32_t buttons; uint64_t start, end, every, hold; } Entry;

static Entry entries[WII_INPUT_SCRIPT_MAX];
static int   n_entries;
static uint64_t origin;

void wii_input_script_clear(void) { n_entries = 0; origin = 0; }
void wii_input_script_origin(uint64_t frame) { origin = frame; }
int  wii_input_script_count(void) { return n_entries; }

static const struct { const char* name; uint32_t bit; } names[] = {
    { "A", WPAD_BUTTON_A }, { "B", WPAD_BUTTON_B }, { "1", WPAD_BUTTON_1 }, { "2", WPAD_BUTTON_2 },
    { "PLUS", WPAD_BUTTON_PLUS }, { "MINUS", WPAD_BUTTON_MINUS }, { "HOME", WPAD_BUTTON_HOME },
    { "UP", WPAD_BUTTON_UP }, { "DOWN", WPAD_BUTTON_DOWN }, { "LEFT", WPAD_BUTTON_LEFT }, { "RIGHT", WPAD_BUTTON_RIGHT },
    { "SHAKE", WII_INPUT_SHAKE }, { "TILTR", WII_INPUT_TILT_R }, { "TILTL", WII_INPUT_TILT_L },
};

static int same_name(const char* name, const char* b, size_t n)
{
    if (strlen(name) != n) return 0;
    for (size_t i = 0; i < n; i++) if (toupper((unsigned char)b[i]) != name[i]) return 0;
    return 1;
}

static int fail(char* err, size_t errlen, const char* entry, size_t len, const char* why)
{
    if (err && errlen) snprintf(err, errlen, "input script entry \"%.*s\": %s", (int)len, entry, why);
    n_entries = 0;
    return -1;
}

/* Reads a decimal number at *p; returns 0 if there is none. */
static int number(const char** p, const char* end, uint64_t* out)
{
    const char* s = *p;
    uint64_t v = 0;
    while (s < end && isdigit((unsigned char)*s)) {
        if (v > (UINT64_MAX - 9) / 10) return 0;
        v = v * 10 + (uint64_t)(*s++ - '0');
    }
    if (s == *p) return 0;
    *p = s; *out = v;
    return 1;
}

static int parse_entry(const char* s, const char* e, Entry* out, char* err, size_t errlen)
{
    const size_t len = (size_t)(e - s);
    const char* at = memchr(s, '@', len);
    if (!at) return fail(err, errlen, s, len, "missing '@'");
    Entry en = { 0, 0, 0, 0, WII_INPUT_SCRIPT_DEFAULT_HOLD };
    for (const char* b = s; b < at;) {
        const char* plus = memchr(b, '+', (size_t)(at - b));
        const char* bend = plus ? plus : at;
        uint32_t bit = 0;
        for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
            if (same_name(names[i].name, b, (size_t)(bend - b))) bit = names[i].bit;
        if (!bit) return fail(err, errlen, s, len, "unknown button (A B 1 2 PLUS MINUS HOME UP DOWN LEFT RIGHT SHAKE TILTR TILTL)");
        en.buttons |= bit;
        b = plus ? plus + 1 : at;
        if (plus && b == at) return fail(err, errlen, s, len, "empty button name");
    }
    if (!en.buttons) return fail(err, errlen, s, len, "no button");
    const char* p = at + 1;
    if (!number(&p, e, &en.start)) return fail(err, errlen, s, len, "missing start frame after '@'");
    en.end = en.start;
    if (p < e && *p == '-') {
        p++;
        if (!number(&p, e, &en.end) || p >= e || *p != '/') return fail(err, errlen, s, len, "repeat needs START-END/EVERY");
        p++;
        if (!number(&p, e, &en.every) || !en.every) return fail(err, errlen, s, len, "EVERY must be a number > 0");
        if (en.end < en.start) return fail(err, errlen, s, len, "END before START");
    }
    if (p < e && *p == ':') {
        p++;
        if (!number(&p, e, &en.hold) || !en.hold) return fail(err, errlen, s, len, "HOLD must be a number > 0");
    }
    if (p != e) return fail(err, errlen, s, len, "unexpected text after the frame numbers");
    if (en.every && en.hold >= en.every) return fail(err, errlen, s, len, "HOLD must be shorter than EVERY (presses would merge)");
    *out = en;
    return 0;
}

int wii_input_script_parse(const char* text, char* err, size_t errlen)
{
    n_entries = 0; origin = 0;
    if (err && errlen) err[0] = 0;
    if (!text || !*text) return fail(err, errlen, "", 0, "empty script");
    const char* s = text;
    Entry tmp[WII_INPUT_SCRIPT_MAX];
    int n = 0;
    for (;;) {
        const char* comma = strchr(s, ',');
        const char* e = comma ? comma : s + strlen(s);
        if (e == s) return fail(err, errlen, s, 0, "empty entry");
        if (n == WII_INPUT_SCRIPT_MAX) return fail(err, errlen, s, (size_t)(e - s), "too many entries");
        if (parse_entry(s, e, &tmp[n], err, errlen) < 0) return -1;
        n++;
        if (!comma) break;
        s = comma + 1;
    }
    memcpy(entries, tmp, sizeof(Entry) * (size_t)n);
    n_entries = n;
    return n;
}

uint32_t wii_input_script_buttons(uint64_t frame)
{
    uint32_t b = 0;
    if (frame < origin) return 0;
    frame -= origin;
    for (int i = 0; i < n_entries; i++) {
        const Entry* en = &entries[i];
        if (frame < en->start) continue;
        uint64_t press = en->start;                               /* start of the latest press at or before frame */
        if (en->every) {
            uint64_t k = (frame - en->start) / en->every;
            press = en->start + k * en->every;
            if (press > en->end) press = en->start + ((en->end - en->start) / en->every) * en->every;
        }
        if (frame - press < en->hold) b |= en->buttons;
    }
    return b;
}

/* ---- tilt: written by the poll thread, read on the guest's --------------------------------------------- */
static int tilt_live;                   /* 32768 + 1/16384 of a g; 0 = never set */
void wii_input_tilt_set(float share)
{
    const float s = share < -1 ? -1 : share > 1 ? 1 : share;
    __atomic_store_n(&tilt_live, (int)(s * 16384.0f) + 32768, __ATOMIC_RELAXED);
}
float wii_input_tilt(uint32_t buttons)
{
    const int t = __atomic_load_n(&tilt_live, __ATOMIC_RELAXED);
    if (t) return (float)(t - 32768) / 16384.0f;
    return (buttons & WII_INPUT_TILT_R ? 0.5f : 0.0f) - (buttons & WII_INPUT_TILT_L ? 0.5f : 0.0f);
}

/* ---- live buttons: set on the poll thread, taken on the guest's thread ---------------------------------- */
static int live_on, live_active;
static uint32_t live_held, live_latch;

void wii_input_live_enable(int on) { __atomic_store_n(&live_on, on, __ATOMIC_RELEASE); }
int  wii_input_live_active(void) { return __atomic_load_n(&live_active, __ATOMIC_ACQUIRE); }

void wii_input_live_set(uint32_t held)
{
    if (!__atomic_load_n(&live_on, __ATOMIC_ACQUIRE)) return;
    const uint32_t press = held & ~__atomic_load_n(&live_held, __ATOMIC_RELAXED);
    /* latch before held: a take in between sees the press in the latch (twice at most, never not at all) */
    if (press) __atomic_fetch_or(&live_latch, press, __ATOMIC_ACQ_REL);
    __atomic_store_n(&live_held, held, __ATOMIC_RELEASE);
    if (press) __atomic_store_n(&live_active, 1, __ATOMIC_RELEASE);
}

uint32_t wii_input_live_take(void)
{
    const uint32_t p = __atomic_exchange_n(&live_latch, 0, __ATOMIC_ACQ_REL);
    return p | __atomic_load_n(&live_held, __ATOMIC_ACQUIRE);
}

uint32_t wii_input_buttons(uint64_t frame, int* live)
{
    const int l = wii_input_live_active();
    if (live) *live = l;
    return l ? wii_input_live_take() : wii_input_script_buttons(frame);
}
