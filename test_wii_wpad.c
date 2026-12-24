/* Tests the Wii Remote HLE core (wii_wpad.c) against the layouts read from the game's KPAD/WPAD code
 * (KPADReadEx error codes and its 0xB0 copy, KPAD work area, connect callback slot). Not against Dolphin:
 * the float fields marked GUESS in wii_wpad.h are only checked for what this code intends. */
#include "wii_wpad.h"
#include "wii_mem.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static uint8_t m1[WII_MEM1_MAP_SIZE], m2[64u << 20];
static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static float f32(uint32_t a) { uint32_t u = wii_load_u32(a); float f; memcpy(&f, &u, 4); return f; }

/* The game's shake detector, transcribed from its code (dGameKeyCore 800B6250, called once per frame after the new
 * acceleration was stored; 0x8C..0x92 = the bytes at +140/+144/+145/+146, 0.28 = the float at 0x8042C5C4). */
typedef struct Det { float a[3], o[3]; int8_t hits, quiet, pause; } Det;
static int det_frame(Det* d, float x, float y, float z)
{
    memcpy(d->o, d->a, sizeof d->o);
    d->a[0] = x; d->a[1] = y; d->a[2] = z;
    if (d->pause) { d->pause--; return 0; }
    const float dy = fabsf(d->a[1] - d->o[1]), dx = fabsf(d->a[0] - d->o[0]), dz = fabsf(d->a[2] - d->o[2]);
    if (dy < 0.28f) {
        if (d->hits && ++d->quiet >= 3) { d->quiet = 0; d->hits = 0; }
        return 0;
    }
    if (++d->hits < 4) return 0;
    if (dz > dy && dz > dx) return 0;
    d->pause = 5; d->hits = 0;
    return 1;
}

enum { FLAG = 0x8042B9FCu, BUF = 0x80500000u, TYPE = 0x80500400u, ERRP = 0x80500404u };

int main(void)
{
    wii_mem_init(m1, m2);
    wii_wpad_reset();
    WiiRemoteInput in;
    int32_t err;
    WiiWpadCall calls[2];

    /* before KPADInitEx: WPAD disabled, KPAD read = -5, no connect events */
    CHECK(wii_wpad_get_status() == WPAD_STATE_DISABLED);
    CHECK(wii_kpad_read(0, BUF, 16, 1, &err) == 0 && err == KPAD_READ_ERR_INIT);
    CHECK(wii_wpad_poll_connect(0, calls) == 0);

    /* default: channel 0 connected, others not */
    CHECK(wii_wpad_probe(0, TYPE) == WPAD_ERR_NONE && wii_load_u32(TYPE) == WPAD_DEV_CORE);
    CHECK(wii_wpad_probe(1, TYPE) == WPAD_ERR_NO_CONTROLLER && wii_load_u32(TYPE) == WPAD_DEV_NOT_FOUND);
    CHECK(wii_wpad_probe(3, 0) == WPAD_ERR_NO_CONTROLLER);
    CHECK(wii_wpad_probe(4, TYPE) == WPAD_ERR_NO_CONTROLLER);           /* out of range: no controller */

    /* KPADInitEx: clears the 4 x 1400 byte work area, sets the flag; a second call changes nothing */
    for (uint32_t i = 0; i < 4 * WII_KPAD_WORK_SIZE; i += 4) wii_store_u32(WII_KPAD_WORK + i, 0xDEADBEEFu);
    wii_store_u32(WII_KPAD_WORK + 4 * WII_KPAD_WORK_SIZE, 0x12345678u);  /* just past it: untouched */
    wii_kpad_init(FLAG);
    CHECK(wii_kpad_initialized() && wii_load_u8(FLAG) == 1);
    CHECK(wii_load_u32(WII_KPAD_WORK) == 0 && wii_load_u32(WII_KPAD_WORK + 4 * WII_KPAD_WORK_SIZE - 4) == 0);
    CHECK(wii_load_u32(WII_KPAD_WORK + 4 * WII_KPAD_WORK_SIZE) == 0x12345678u);
    CHECK(wii_wpad_get_status() == WPAD_STATE_SETUP);
    wii_store_u32(WII_KPAD_WORK + 8, 77);
    wii_kpad_init(FLAG);
    CHECK(wii_load_u32(WII_KPAD_WORK + 8) == 77);

    /* callback setters return the previous value, per channel and kind */
    CHECK(wii_wpad_set_callback(WII_WPAD_CB_CONNECT, 0, 0x80001000u) == 0);
    CHECK(wii_wpad_set_callback(WII_WPAD_CB_CONNECT, 0, 0x80001100u) == 0x80001000u);
    CHECK(wii_wpad_set_callback(WII_WPAD_CB_EXTENSION, 0, 0x80002000u) == 0);
    CHECK(wii_wpad_set_callback(WII_WPAD_CB_CONNECT, 1, 0x80003000u) == 0);
    CHECK(wii_wpad_set_callback(WII_WPAD_CB_CONNECT, 4, 0x80003000u) == 0);   /* ignored */

    /* connect event for channel 0: WPAD-level callback, then KPAD's game callback (work+1360) */
    wii_store_u32(WII_KPAD_WORK + WII_KPAD_CONNECT_CB, 0x80004000u);
    CHECK(wii_wpad_poll_connect(0, calls) == 2);
    CHECK(calls[0].fn == 0x80001100u && calls[0].r3 == 0 && calls[0].r4 == (uint32_t)WPAD_ERR_NONE);
    CHECK(calls[1].fn == 0x80004000u && calls[1].r3 == 0 && calls[1].r4 == (uint32_t)WPAD_ERR_NONE);
    CHECK(wii_wpad_poll_connect(0, calls) == 0);              /* reported once */
    CHECK(wii_wpad_poll_connect(1, calls) == 0);              /* channel 1 never connected */

    /* no remote on channel 1: -2, and KPADReadEx (not KPADRead) marks the buffer */
    memset(m1 + (BUF & 0x01FFFFFF), 0xAA, WII_KPAD_STATUS_SIZE);
    CHECK(wii_kpad_read(1, BUF, 16, 0, &err) == 0 && err == KPAD_READ_ERR_NO_CONTROLLER);
    CHECK(wii_load_u8(BUF + KPAD_DEV_TYPE) == 0xAA);
    CHECK(wii_kpad_read(1, BUF, 16, 1, &err) == 0 && err == KPAD_READ_ERR_NO_CONTROLLER);
    CHECK(wii_load_u8(BUF + KPAD_DEV_TYPE) == WPAD_DEV_NOT_FOUND && wii_load_u8(BUF + KPAD_DATA_FORMAT) == 0 &&
          (int8_t)wii_load_u8(BUF + KPAD_WPAD_ERR) == -1 && wii_load_u8(BUF + KPAD_DPD_VALID) == 0xAA);
    CHECK(wii_kpad_read(0, 0, 16, 1, &err) == 0 && err == KPAD_READ_ERR_NO_DATA);
    CHECK(wii_kpad_read(0, BUF, 0, 1, &err) == 0 && err == KPAD_READ_ERR_NO_DATA);

    /* neutral sample */
    memset(m1 + (BUF & 0x01FFFFFF), 0xAA, 2 * WII_KPAD_STATUS_SIZE);
    CHECK(wii_kpad_read(0, BUF, 16, 1, &err) == 1 && err == KPAD_READ_ERR_NONE);
    CHECK(wii_load_u32(BUF + KPAD_HOLD) == 0 && wii_load_u32(BUF + KPAD_TRIG) == 0 && wii_load_u32(BUF + KPAD_RELEASE) == 0);
    CHECK(f32(BUF + KPAD_ACC) == 0.0f && f32(BUF + KPAD_ACC + 4) == -1.0f && f32(BUF + KPAD_ACC + 8) == 0.0f);
    CHECK(f32(BUF + KPAD_ACC_VALUE) == 1.0f && f32(BUF + KPAD_ACC_SPEED) == 0.0f);
    CHECK(f32(BUF + KPAD_HORIZON) == 1.0f && f32(BUF + KPAD_HORIZON + 4) == 0.0f && f32(BUF + KPAD_ACC_VERTICAL) == 1.0f);
    CHECK(wii_load_u8(BUF + KPAD_DEV_TYPE) == WPAD_DEV_CORE && wii_load_u8(BUF + KPAD_WPAD_ERR) == 0 &&
          wii_load_u8(BUF + KPAD_DPD_VALID) == 0 && wii_load_u8(BUF + KPAD_DATA_FORMAT) == WPAD_FMT_CORE_ACC);
    CHECK(wii_load_u32(BUF + KPAD_EX_STATUS) == 0 && wii_load_u32(BUF + WII_KPAD_STATUS_SIZE - 4) == 0);
    CHECK(wii_load_u8(BUF + WII_KPAD_STATUS_SIZE) == 0xAA);   /* only one sample written */

    /* buttons: hold/trig/release across reads; non-core bits are masked like KPADReadEx (0x9F1F) */
    wii_wpad_get_input(0, &in);
    in.buttons = WPAD_BUTTON_2 | WPAD_BUTTON_RIGHT | 0x2000;
    wii_wpad_set_input(0, &in);
    CHECK(wii_kpad_read(0, BUF, 1, 0, &err) == 1);
    CHECK(wii_load_u32(BUF + KPAD_HOLD) == (WPAD_BUTTON_2 | WPAD_BUTTON_RIGHT));
    CHECK(wii_load_u32(BUF + KPAD_TRIG) == (WPAD_BUTTON_2 | WPAD_BUTTON_RIGHT) && wii_load_u32(BUF + KPAD_RELEASE) == 0);
    in.buttons = WPAD_BUTTON_2 | WPAD_BUTTON_1;
    wii_wpad_set_input(0, &in);
    CHECK(wii_kpad_read(0, BUF, 1, 0, &err) == 1);
    CHECK(wii_load_u32(BUF + KPAD_HOLD) == (WPAD_BUTTON_2 | WPAD_BUTTON_1));
    CHECK(wii_load_u32(BUF + KPAD_TRIG) == WPAD_BUTTON_1 && wii_load_u32(BUF + KPAD_RELEASE) == WPAD_BUTTON_RIGHT);
    CHECK(wii_kpad_read(0, BUF, 1, 0, &err) == 1 && wii_load_u32(BUF + KPAD_TRIG) == 0 && wii_load_u32(BUF + KPAD_RELEASE) == 0);

    /* a tap released before the next read is still seen by exactly one read */
    in.buttons = WPAD_BUTTON_2 | WPAD_BUTTON_1 | WPAD_BUTTON_A;
    wii_wpad_set_input(0, &in);
    in.buttons = WPAD_BUTTON_2 | WPAD_BUTTON_1;
    wii_wpad_set_input(0, &in);
    CHECK(wii_kpad_read(0, BUF, 1, 0, &err) == 1 && wii_load_u32(BUF + KPAD_TRIG) == WPAD_BUTTON_A);
    CHECK(wii_load_u32(BUF + KPAD_HOLD) == (WPAD_BUTTON_2 | WPAD_BUTTON_1 | WPAD_BUTTON_A));
    CHECK(wii_kpad_read(0, BUF, 1, 0, &err) == 1 && wii_load_u32(BUF + KPAD_TRIG) == 0 && wii_load_u32(BUF + KPAD_RELEASE) == WPAD_BUTTON_A);
    CHECK(wii_load_u32(BUF + KPAD_HOLD) == (WPAD_BUTTON_2 | WPAD_BUTTON_1));
    CHECK(wii_kpad_read(0, BUF, 1, 0, &err) == 1 && wii_load_u32(BUF + KPAD_RELEASE) == 0);

    /* wii_wpad_shake: the game's detector reports exactly one shake per call, on the 4th read, whatever came before;
       a second call during the detector's pause is not lost; no shake without a call */
    {
        Det d = { {0, -1, 0}, {0, -1, 0}, 0, 0, 0 };
        int idle = 0;
        for (int i = 0; i < 50; i++) { wii_kpad_read(0, BUF, 1, 0, &err); idle += det_frame(&d, f32(BUF + KPAD_ACC), f32(BUF + KPAD_ACC + 4), f32(BUF + KPAD_ACC + 8)); }
        CHECK(idle == 0);
        int bad_n = 0, bad_at = 0;
        for (int gap = 9; gap < 60; gap++) {                 /* one press, then `gap` reads until the next press */
            int n = 0, at = -1;
            wii_wpad_shake(0);
            for (int i = 0; i < gap; i++) {
                wii_kpad_read(0, BUF, 1, 0, &err);
                if (det_frame(&d, f32(BUF + KPAD_ACC), f32(BUF + KPAD_ACC + 4), f32(BUF + KPAD_ACC + 8))) { n++; if (at < 0) at = i + 1; }
            }
            bad_n += n != 1; bad_at += at != 4;
        }
        CHECK(bad_n == 0); CHECK(bad_at == 0);
        int lost = 0;
        for (int second = 1; second < 25; second++) {         /* second press 1..24 reads after the first: 2 shakes */
            for (int i = 0; i < 40; i++) { wii_kpad_read(0, BUF, 1, 0, &err); det_frame(&d, f32(BUF + KPAD_ACC), f32(BUF + KPAD_ACC + 4), f32(BUF + KPAD_ACC + 8)); }
            int n = 0;
            for (int i = 0; i < 40; i++) {
                if (i == 0 || i == second) wii_wpad_shake(0);
                wii_kpad_read(0, BUF, 1, 0, &err);
                n += det_frame(&d, f32(BUF + KPAD_ACC), f32(BUF + KPAD_ACC + 4), f32(BUF + KPAD_ACC + 8));
            }
            lost += n != 2;
        }
        CHECK(lost == 0);
        wii_kpad_read(0, BUF, 1, 0, &err);
        CHECK(f32(BUF + KPAD_ACC + 4) == -1.0f);              /* back at rest */
        wii_wpad_shake(9);                                    /* ignored */
    }

    /* tilt: what the game turns into its angle (16384 * acc_vertical.y, 800B61A0); + = the right end lower. The formula of KPAD's 801EB030 */
    for (int i = -10; i <= 10; i++) {
        const float share = (float)i / 10.0f;
        int32_t e;
        wii_wpad_tilt(0, share);
        CHECK(wii_kpad_read(0, BUF, 1, 1, &e) == 1 && e == KPAD_READ_ERR_NONE);
        const float x = f32(BUF + KPAD_ACC), y = f32(BUF + KPAD_ACC + 4), z = f32(BUF + KPAD_ACC + 8);
        CHECK(fabsf(f32(BUF + KPAD_ACC_VERTICAL + 4) - share) < 1e-5f && fabsf(f32(BUF + KPAD_ACC_VERTICAL) - sqrtf(1 - share * share)) < 1e-5f);
        CHECK(fabsf(-z - share) < 1e-6f && x == 0 && fabsf(x * x + y * y + z * z - 1) < 1e-5f);
    }
    wii_wpad_tilt(0, 7); { WiiRemoteInput t; wii_wpad_get_input(0, &t); CHECK(t.acc[2] == -1 && t.acc[1] == 0); }
    wii_wpad_tilt(9, 1); wii_wpad_tilt(-1, 1);
    wii_wpad_tilt(0, 0); { WiiRemoteInput t; int32_t e; wii_wpad_get_input(0, &t); CHECK(t.acc[0] == 0 && t.acc[1] == -1 && t.acc[2] == 0); wii_kpad_read(0, BUF, 1, 1, &e);
        CHECK(f32(BUF + KPAD_ACC_VERTICAL) == 1.0f && wii_load_u32(BUF + KPAD_ACC_VERTICAL + 4) == 0); }
    /* acceleration (shake): |acc| and its change */
    in.acc[0] = 3.0f; in.acc[1] = -4.0f; in.acc[2] = 0.0f;
    wii_wpad_set_input(0, &in);
    CHECK(wii_kpad_read(0, BUF, 1, 0, &err) == 1);
    CHECK(f32(BUF + KPAD_ACC) == 3.0f && fabsf(f32(BUF + KPAD_ACC_VALUE) - 5.0f) < 1e-6f && fabsf(f32(BUF + KPAD_ACC_SPEED) - 4.0f) < 1e-6f);

    /* disconnect: -1 event, then reads fail; reconnect: events again and trig restarts from 0 */
    in.connected = 0;
    wii_wpad_set_input(0, &in);
    CHECK(wii_wpad_poll_connect(0, calls) == 2 && calls[0].r4 == (uint32_t)WPAD_ERR_NO_CONTROLLER && calls[1].r4 == (uint32_t)WPAD_ERR_NO_CONTROLLER);
    CHECK(wii_kpad_read(0, BUF, 1, 1, &err) == 0 && err == KPAD_READ_ERR_NO_CONTROLLER);
    CHECK(wii_wpad_probe(0, TYPE) == WPAD_ERR_NO_CONTROLLER);
    in.connected = 1;
    wii_wpad_set_input(0, &in);
    wii_store_u32(WII_KPAD_WORK + WII_KPAD_CONNECT_CB, 0);          /* game cleared its callback */
    CHECK(wii_wpad_poll_connect(0, calls) == 1 && calls[0].fn == 0x80001100u && calls[0].r4 == 0);
    CHECK(wii_kpad_read(0, BUF, 1, 0, &err) == 1 && wii_load_u32(BUF + KPAD_TRIG) == (WPAD_BUTTON_2 | WPAD_BUTTON_1));

    /* motor */
    CHECK(!wii_wpad_motor(0));
    wii_wpad_control_motor(0, 1);
    CHECK(wii_wpad_motor(0));
    wii_wpad_control_motor(0, 0);
    CHECK(!wii_wpad_motor(0));
    wii_wpad_control_motor(9, 1);
    CHECK(!wii_wpad_motor(9));

    /* WPADGetInfoAsync core: layout of the SDK parser 801E6D10 */
    {
        const uint32_t INFO = 0x80100400u;
        for (uint32_t i = 0; i < 32; i += 4) wii_store_u32(INFO + i, 0xEEEEEEEEu);
        CHECK(wii_wpad_get_info(0, INFO) == WPAD_ERR_NONE);
        CHECK(wii_load_u32(INFO + WPAD_INFO_DPD) == 0 && wii_load_u32(INFO + WPAD_INFO_SPEAKER) == 0);
        CHECK(wii_load_u32(INFO + WPAD_INFO_ATTACH) == 0 && wii_load_u32(INFO + WPAD_INFO_LOWBAT) == 0);
        CHECK(wii_load_u32(INFO + WPAD_INFO_NEAREMPTY) == 0);
        CHECK(wii_load_u8(INFO + WPAD_INFO_BATTERY) == 4 && wii_load_u8(INFO + WPAD_INFO_LED) == 1);
        CHECK(wii_load_u8(INFO + WPAD_INFO_PROTOCOL) == 0 && wii_load_u8(INFO + WPAD_INFO_FIRMWARE) == 0);
        CHECK(wii_load_u32(INFO + WPAD_INFO_SIZE) == 0xEEEEEEEEu);        /* nothing past 24 bytes */
        wii_wpad_set_battery(0, 1);
        CHECK(wii_wpad_get_info(0, INFO) == 0 && wii_load_u8(INFO + WPAD_INFO_BATTERY) == 1 && wii_load_u32(INFO + WPAD_INFO_LOWBAT) == 1);
        wii_wpad_set_battery(0, 9);                                          /* clamped */
        CHECK(wii_wpad_get_info(0, INFO) == 0 && wii_load_u8(INFO + WPAD_INFO_BATTERY) == 4);
        for (uint32_t i = 0; i < 32; i += 4) wii_store_u32(INFO + i, 0xEEEEEEEEu);
        CHECK(wii_wpad_get_info(1, INFO) == WPAD_ERR_NO_CONTROLLER);       /* not connected: untouched */
        CHECK(wii_wpad_get_info(7, INFO) == WPAD_ERR_NO_CONTROLLER);
        CHECK(wii_load_u32(INFO) == 0xEEEEEEEEu && wii_load_u32(INFO + 20) == 0xEEEEEEEEu);
        WiiRemoteInput r1 = { 1, 0, { 0, -1, 0 } };
        wii_wpad_set_input(2, &r1);
        CHECK(wii_wpad_get_info(2, INFO) == 0 && wii_load_u8(INFO + WPAD_INFO_LED) == 4);  /* LED 3 for channel 2 */
        r1.connected = 0;
        wii_wpad_set_input(2, &r1);
    }

    /* reset restores the default */
    wii_wpad_reset();
    CHECK(!wii_kpad_initialized() && wii_wpad_probe(0, 0) == 0 && wii_wpad_set_callback(WII_WPAD_CB_CONNECT, 0, 0) == 0);
    CHECK(wii_wpad_get_info(0, 0x80100400u) == 0 && wii_load_u8(0x80100400u + WPAD_INFO_BATTERY) == 4);   /* battery reset */

    printf("wii_wpad: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
