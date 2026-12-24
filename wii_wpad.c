/* wii_wpad.c - Wii Remote HLE core (see wii_wpad.h). No guest registers here: the hooks marshal them. */
#include "wii_wpad.h"
#include "wii_mem.h"
#include <math.h>
#include <string.h>

void (*wii_wpad_fatal_hook)(const char* why);

typedef struct Chan {
    WiiRemoteInput in;
    int      reported;          /* connected state the game was last told about */
    uint32_t prev_buttons;
    uint32_t latch;             /* pressed since the last KPAD read (kept even if released again) */
    int      shake;             /* KPAD reads left of a shake: > REST = acc.y swings, else its pause */
    int      shake_want;        /* a shake asked for, not started yet */
    float    prev_acc_value;
    uint32_t cb[WII_WPAD_CB_COUNT];
    int      motor;
    uint8_t  battery;           /* WPADInfo battery level 0-4 */
} Chan;

static Chan chans[WII_WPAD_MAX_CHAN];
static int  kpad_init;

void wii_wpad_reset(void)
{
    memset(chans, 0, sizeof chans);
    kpad_init = 0;
    for (int c = 0; c < WII_WPAD_MAX_CHAN; c++) {
        chans[c].in.acc[1] = -1.0f;
        chans[c].prev_acc_value = 1.0f;
        chans[c].battery = 4;
    }
    chans[0].in.connected = 1;
}

void wii_wpad_set_input(int chan, const WiiRemoteInput* in)
{
    if (chan < 0 || chan >= WII_WPAD_MAX_CHAN) return;
    Chan* c = &chans[chan];
    c->latch |= in->buttons & ~c->in.buttons;
    c->in = *in;
}

void wii_wpad_shake(int chan)
{
    if (chan >= 0 && chan < WII_WPAD_MAX_CHAN) chans[chan].shake_want = 1;
}

void wii_wpad_get_input(int chan, WiiRemoteInput* out)
{
    if (chan >= 0 && chan < WII_WPAD_MAX_CHAN) *out = chans[chan].in;
}

void wii_kpad_init(uint32_t init_flag_addr)
{
    if (kpad_init) return;                      /* the game's KPADInitEx also returns early when already set */
    for (uint32_t i = 0; i < 4 * WII_KPAD_WORK_SIZE; i += 4) wii_store_u32(WII_KPAD_WORK + i, 0);
    wii_store_u8(init_flag_addr, 1);
    kpad_init = 1;
}

int wii_kpad_initialized(void) { return kpad_init; }

int wii_wpad_get_status(void) { return kpad_init ? WPAD_STATE_SETUP : WPAD_STATE_DISABLED; }

static int connected(uint32_t chan) { return chan < WII_WPAD_MAX_CHAN && chans[chan].in.connected; }

int32_t wii_wpad_probe(uint32_t chan, uint32_t type_ptr)
{
    const int on = connected(chan);
    if (type_ptr) wii_store_u32(type_ptr, on ? WPAD_DEV_CORE : WPAD_DEV_NOT_FOUND);
    return on ? WPAD_ERR_NONE : WPAD_ERR_NO_CONTROLLER;
}

uint32_t wii_wpad_set_callback(int which, uint32_t chan, uint32_t cb)
{
    if (chan >= WII_WPAD_MAX_CHAN || which < 0 || which >= WII_WPAD_CB_COUNT) return 0;
    const uint32_t old = chans[chan].cb[which];
    chans[chan].cb[which] = cb;
    return old;
}

void wii_wpad_control_motor(uint32_t chan, uint32_t cmd)
{
    if (chan < WII_WPAD_MAX_CHAN) chans[chan].motor = cmd != 0;
}

int wii_wpad_motor(uint32_t chan) { return chan < WII_WPAD_MAX_CHAN ? chans[chan].motor : 0; }

void wii_wpad_set_battery(uint32_t chan, uint8_t level)
{
    if (chan < WII_WPAD_MAX_CHAN) chans[chan].battery = level > 4 ? 4 : level;
}

int32_t wii_wpad_get_info(uint32_t chan, uint32_t info)
{
    if (!connected(chan)) return WPAD_ERR_NO_CONTROLLER;    /* buffer untouched, like the SDK's early exit */
    const uint8_t level = chans[chan].battery;
    wii_store_u32(info + WPAD_INFO_DPD, 0);                 /* IR camera off (our data format has no DPD) */
    wii_store_u32(info + WPAD_INFO_SPEAKER, 0);             /* speaker not enabled (not modelled) */
    wii_store_u32(info + WPAD_INFO_ATTACH, 0);              /* no extension */
    wii_store_u32(info + WPAD_INFO_LOWBAT, level <= 1);     /* GUESS: remote sets the flag at level <= 1 */
    wii_store_u32(info + WPAD_INFO_NEAREMPTY, level == 0);  /* GUESS */
    wii_store_u8(info + WPAD_INFO_BATTERY, level);
    wii_store_u8(info + WPAD_INFO_LED, (uint8_t)(1u << chan)); /* GUESS: LED n+1 lit for channel n */
    wii_store_u8(info + WPAD_INFO_PROTOCOL, 0);             /* the parser always writes 0 */
    wii_store_u8(info + WPAD_INFO_FIRMWARE, 0);             /* status report byte 5 & 0xF0; 0 assumed */
    return WPAD_ERR_NONE;
}

int wii_wpad_poll_connect(uint32_t chan, WiiWpadCall calls[2])
{
    if (chan >= WII_WPAD_MAX_CHAN || !kpad_init) return 0;
    Chan* c = &chans[chan];
    const int on = c->in.connected != 0;
    if (on == c->reported) return 0;
    c->reported = on;
    if (on) { c->prev_buttons = 0; c->latch = 0; c->shake = c->shake_want = 0; c->prev_acc_value = 1.0f; }
    const uint32_t reason = on ? (uint32_t)WPAD_ERR_NONE : (uint32_t)WPAD_ERR_NO_CONTROLLER;
    int n = 0;
    if (c->cb[WII_WPAD_CB_CONNECT]) calls[n++] = (WiiWpadCall){ c->cb[WII_WPAD_CB_CONNECT], chan, reason };
    const uint32_t kcb = wii_load_u32(WII_KPAD_WORK + chan * WII_KPAD_WORK_SIZE + WII_KPAD_CONNECT_CB);
    if (kcb) calls[n++] = (WiiWpadCall){ kcb, chan, reason };
    return n;
}

static void put_f32(uint32_t a, float f) { uint32_t u; memcpy(&u, &f, 4); wii_store_u32(a, u); }

void wii_wpad_tilt(int chan, float share)
{
    if (chan < 0 || chan >= WII_WPAD_MAX_CHAN) return;
    const float s = share < -1 ? -1 : share > 1 ? 1 : share;
    float* const a = chans[chan].in.acc;
    a[0] = 0; a[1] = -sqrtf(1.0f - s * s); a[2] = s != 0 ? -s : 0;
}

int32_t wii_kpad_read(uint32_t chan, uint32_t buf, uint32_t len, int is_ex, int32_t* err)
{
    if (!kpad_init) { *err = KPAD_READ_ERR_INIT; return 0; }
    if (!connected(chan)) {
        *err = KPAD_READ_ERR_NO_CONTROLLER;
        if (is_ex && buf) {                     /* what the game's KPADReadEx writes in this case */
            wii_store_u8(buf + KPAD_DEV_TYPE, WPAD_DEV_NOT_FOUND);
            wii_store_u8(buf + KPAD_DATA_FORMAT, 0);
            wii_store_u8(buf + KPAD_WPAD_ERR, (uint8_t)WPAD_ERR_NO_CONTROLLER);
        }
        return 0;
    }
    if (!buf || !len) { *err = KPAD_READ_ERR_NO_DATA; return 0; }

    Chan* c = &chans[chan];
    const uint32_t hold = (c->in.buttons | c->latch) & WPAD_CORE_BUTTON_MASK;
    c->latch = 0;
    float a[3] = { c->in.acc[0], c->in.acc[1], c->in.acc[2] };
    if (!c->shake && c->shake_want) { c->shake_want = 0; c->shake = WII_WPAD_SHAKE_READS + WII_WPAD_SHAKE_REST; }
    if (c->shake) {
        if (c->shake > WII_WPAD_SHAKE_REST) a[1] += c->shake & 1 ? 1.0f : -1.0f;
        c->shake--;
    }
    const float acc_value = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);   /* GUESS: |acc| */

    for (uint32_t i = 0; i < WII_KPAD_STATUS_SIZE; i += 4) wii_store_u32(buf + i, 0);
    wii_store_u32(buf + KPAD_HOLD, hold);
    wii_store_u32(buf + KPAD_TRIG, hold & ~c->prev_buttons);
    wii_store_u32(buf + KPAD_RELEASE, c->prev_buttons & ~hold);
    put_f32(buf + KPAD_ACC + 0, a[0]);
    put_f32(buf + KPAD_ACC + 4, a[1]);
    put_f32(buf + KPAD_ACC + 8, a[2]);
    put_f32(buf + KPAD_ACC_VALUE, acc_value);
    put_f32(buf + KPAD_ACC_SPEED, acc_value - c->prev_acc_value);       /* GUESS: change of acc_value */
    put_f32(buf + KPAD_HORIZON, 1.0f);           /* level, no pointer: horizon (1,0) (GUESS) */
    /* acc_vertical: the original (801EB030) takes the unit vector (sqrt(x^2 + y^2), -z) and smooths it over KPAD's samples; the input is smooth
     * already. A shake (which is only simulated above) does not count. */
    const float* const r = c->in.acc;
    const float flat = r[0] * r[0] + r[1] * r[1], g = sqrtf(flat + r[2] * r[2]);
    put_f32(buf + KPAD_ACC_VERTICAL, g > 0 ? sqrtf(flat) / g : 1.0f);
    put_f32(buf + KPAD_ACC_VERTICAL + 4, r[2] != 0 ? -r[2] / g : 0.0f);
    wii_store_u8(buf + KPAD_DEV_TYPE, WPAD_DEV_CORE);
    wii_store_u8(buf + KPAD_WPAD_ERR, (uint8_t)WPAD_ERR_NONE);
    wii_store_u8(buf + KPAD_DPD_VALID, 0);       /* no IR pointer */
    wii_store_u8(buf + KPAD_DATA_FORMAT, WPAD_FMT_CORE_ACC);

    c->prev_buttons = hold;
    c->prev_acc_value = acc_value;
    *err = KPAD_READ_ERR_NONE;
    return 1;
}
