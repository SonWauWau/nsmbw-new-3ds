/*
 * wii_wpad.h - Wii Remote HLE at the WPAD/KPAD API level. The Bluetooth stack (WUD/BTE/HCI, /dev/usb/oh1)
 * never runs: KPADInitEx is replaced, so WPADInit (its only caller) is never reached.
 *
 * Model: up to 4 virtual remotes fed by the host input layer (wii_wpad_set_input). Default after reset:
 * a core remote (no extension) connected on channel 0, no buttons, at rest. The game sees it through
 *   KPADRead/KPADReadEx  -> one KPADStatus (0xB0 bytes) per call, newest sample only
 *   WPADProbe / WPADGetStatus
 *   connect callbacks    -> fired on the first KPAD read after a connection change
 * Layouts and constants come from the game's own SDK code (see nsmbw_hle.cpp for each address);
 * values marked GUESS are not verified against hardware or Dolphin.
 * Anything not modelled is reported through wii_wpad_fatal_hook by the hook, never faked.
 */
#ifndef WII_WPAD_H
#define WII_WPAD_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WII_WPAD_MAX_CHAN 4
#define WII_KPAD_STATUS_SIZE 0xB0u      /* KPADReadEx copies 22 x 8 bytes per sample */

/* WPAD core button bits (KPADReadEx masks hold with 0x9F1F = all of these) */
enum {
    WPAD_BUTTON_LEFT = 0x0001, WPAD_BUTTON_RIGHT = 0x0002, WPAD_BUTTON_DOWN = 0x0004, WPAD_BUTTON_UP = 0x0008,
    WPAD_BUTTON_PLUS = 0x0010, WPAD_BUTTON_2 = 0x0100, WPAD_BUTTON_1 = 0x0200, WPAD_BUTTON_B = 0x0400,
    WPAD_BUTTON_A = 0x0800, WPAD_BUTTON_MINUS = 0x1000, WPAD_BUTTON_HOME = 0x8000,
    WPAD_CORE_BUTTON_MASK = 0x9F1F
};
enum { WPAD_DEV_CORE = 0, WPAD_DEV_NOT_FOUND = 253 };
enum { WPAD_STATE_DISABLED = 0, WPAD_STATE_SETUP = 3 };          /* KPADReadEx requires 3 */
enum { WPAD_ERR_NONE = 0, WPAD_ERR_NO_CONTROLLER = -1 };
enum { WPAD_FMT_CORE_ACC = 1 };   /* table 0x80345770, core entry with DPD off; which entry applies is a GUESS */
enum { KPAD_READ_ERR_NONE = 0, KPAD_READ_ERR_NO_DATA = -1, KPAD_READ_ERR_NO_CONTROLLER = -2,
       KPAD_READ_ERR_SETUP = -3, KPAD_READ_ERR_LOCKED = -4, KPAD_READ_ERR_INIT = -5 };

/* KPADStatus field offsets (0xB0 bytes). dev_type 0x5C, wpad_err 0x5D, data_format 0x5F and the
 * button words 0/4/8 are confirmed by the game's KPADReadEx/KPADInitEx; the float block follows the
 * SDK header layout from memory (GUESS until compared with a Dolphin snapshot). */
enum {
    KPAD_HOLD = 0x00, KPAD_TRIG = 0x04, KPAD_RELEASE = 0x08, KPAD_ACC = 0x0C, KPAD_ACC_VALUE = 0x18,
    KPAD_ACC_SPEED = 0x1C, KPAD_POS = 0x20, KPAD_VEC = 0x28, KPAD_SPEED = 0x30, KPAD_HORIZON = 0x34,
    KPAD_HORI_VEC = 0x3C, KPAD_HORI_SPEED = 0x44, KPAD_DIST = 0x48, KPAD_DIST_VEC = 0x4C,
    KPAD_DIST_SPEED = 0x50, KPAD_ACC_VERTICAL = 0x54, KPAD_DEV_TYPE = 0x5C, KPAD_WPAD_ERR = 0x5D,
    KPAD_DPD_VALID = 0x5E, KPAD_DATA_FORMAT = 0x5F, KPAD_EX_STATUS = 0x60
};

/* KPAD's per-channel work area (the game's KPADInitEx clears 4 x 1400 bytes there). */
#define WII_KPAD_WORK      0x803A1AC8u
#define WII_KPAD_WORK_SIZE 1400u
#define WII_KPAD_CONNECT_CB 1360u       /* KPADSetConnectCallback stores the game's callback here */

typedef struct WiiRemoteInput {
    int      connected;
    uint32_t buttons;       /* WPAD_BUTTON_* */
    float    acc[3];        /* KPAD acc vector in g. At rest, face up: (0, -1, 0) (GUESS, axis signs from memory) */
    /* z = along the remote (sideways: along the player's left-right axis); -z is what the game's tilt comes from (KPAD 801EB030) */
} WiiRemoteInput;

/* Shake (spin jump etc.): the game's detector is dGameKeyCore 800B6250, read once per game frame from KPADRead's
 * newest sample: |acc.y - last acc.y| >= 0.28 (DOL constant 0x8042C5C4) counts up (2 quiet frames in between are
 * forgiven, the 3rd resets), the 4th count = one shake unless the z axis changed more than x and y, then 5 frames
 * are ignored. wii_wpad_shake: the next WII_WPAD_SHAKE_READS reads swing acc.y by +-1 g (so it is counted in game
 * frames, not retraces) = one shake on the 4th read, then WII_WPAD_SHAKE_REST reads at rest (the game's pause) before
 * another one can start. A call during that time is kept (one, not more) and starts right after it. */
#define WII_WPAD_SHAKE_READS 4
#define WII_WPAD_SHAKE_REST 5

typedef struct WiiWpadCall { uint32_t fn, r3, r4; } WiiWpadCall;   /* guest callback to run: fn(r3, r4) */

enum { WII_WPAD_CB_CONNECT, WII_WPAD_CB_EXTENSION, WII_WPAD_CB_SLOT2208, WII_WPAD_CB_COUNT };

void     wii_wpad_reset(void);                      /* default input, not initialised, no callbacks */
void     wii_wpad_set_input(int chan, const WiiRemoteInput* in);
void     wii_wpad_get_input(int chan, WiiRemoteInput* out);
void     wii_wpad_tilt(int chan, float share);      /* the remote at rest, tipped: `share` (-1..1) of gravity along it, + = its right end lower */
/* Buttons newly pressed in wii_wpad_set_input stay visible until one KPAD read has returned them, even if they are
 * released before it (a short tap while the game runs slowly). */
void     wii_wpad_shake(int chan);                  /* one shake, see above */

/* KPADInitEx HLE: clears KPAD's work area (so its callback slots are 0), sets KPAD's init flag byte. */
void     wii_kpad_init(uint32_t init_flag_addr);
int      wii_kpad_initialized(void);

int      wii_wpad_get_status(void);                 /* WPADGetStatus */
int32_t  wii_wpad_probe(uint32_t chan, uint32_t type_ptr);       /* WPADProbe(chan, u32* type) */
uint32_t wii_wpad_set_callback(int which, uint32_t chan, uint32_t cb);   /* returns the previous one */
void     wii_wpad_control_motor(uint32_t chan, uint32_t cmd);    /* WPADControlMotor: recorded only */
int      wii_wpad_motor(uint32_t chan);

/* WPADInfo (24 bytes), as the SDK's status-report parser 801E6D10 fills it (offsets confirmed there;
 * report 0x20 byte 3 = flags, byte 6 = raw battery, mapped to 0-4 with thresholds 85/68/51/3). */
enum {
    WPAD_INFO_DPD = 0, WPAD_INFO_SPEAKER = 4, WPAD_INFO_ATTACH = 8, WPAD_INFO_LOWBAT = 12,
    WPAD_INFO_NEAREMPTY = 16, WPAD_INFO_BATTERY = 20, WPAD_INFO_LED = 21, WPAD_INFO_PROTOCOL = 22,
    WPAD_INFO_FIRMWARE = 23, WPAD_INFO_SIZE = 24
};
void     wii_wpad_set_battery(uint32_t chan, uint8_t level);         /* 0-4, default 4 (full) */
/* WPADGetInfoAsync core: fills info for a connected remote and returns 0, else returns -1 and writes
 * nothing. The hook runs the callback. */
int32_t  wii_wpad_get_info(uint32_t chan, uint32_t info);

/* Connection change not yet reported for chan: fills up to 2 callbacks (WPAD-level connect callback
 * set by the game, then KPAD's game callback) with (chan, 0 connected / -1 gone) and marks it reported. */
int      wii_wpad_poll_connect(uint32_t chan, WiiWpadCall calls[2]);

/* KPADRead/KPADReadEx (shared body): writes at most one KPADStatus to buf, returns the sample count,
 * *err = KPAD_READ_ERR_*. is_ex as the game passes it (1 = KPADReadEx). */
int32_t  wii_kpad_read(uint32_t chan, uint32_t buf, uint32_t len, int is_ex, int32_t* err);

extern void (*wii_wpad_fatal_hook)(const char* why);

#ifdef __cplusplus
}
#endif
#endif
