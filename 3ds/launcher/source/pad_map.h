/* pad_map.h - 3DS buttons -> Wii Remote held sideways (NSMBW's way to play). Pure, tested on the host
 * (test_3ds_pad.c); main.c checks PAD_* against libctru's KEY_*.
 *
 * Sideways remote: the D-pad is on the left, the remote's top points left. Its DOWN is screen right (seen on the
 * world map, HANDOFF 2026-12-12), so UP = left, RIGHT = up, LEFT = down.
 *   D-pad / circle pad  move          A, B  2 (jump, OK)       X, Y  1 (run, throw, back)
 *   R, ZR               shake (spin)  L     A                  ZL    B
 *   START               +  (pause)    SELECT  -                START + SELECT held together: stop the launcher */
#ifndef PAD_MAP_H
#define PAD_MAP_H
#include <stdint.h>
#include "wii_wpad.h"
#include "wii_input_script.h"

enum {
    PAD_A = 1 << 0, PAD_B = 1 << 1, PAD_SELECT = 1 << 2, PAD_START = 1 << 3,
    PAD_DRIGHT = 1 << 4, PAD_DLEFT = 1 << 5, PAD_DUP = 1 << 6, PAD_DDOWN = 1 << 7,
    PAD_R = 1 << 8, PAD_L = 1 << 9, PAD_X = 1 << 10, PAD_Y = 1 << 11, PAD_ZL = 1 << 14, PAD_ZR = 1 << 15,
    PAD_CRIGHT = 1 << 28, PAD_CLEFT = 1 << 29, PAD_CUP = 1 << 30
};
#define PAD_CDOWN (1u << 31)

static inline int pad_quit(uint32_t k) { return (k & (PAD_START | PAD_SELECT)) == (PAD_START | PAD_SELECT); }

static inline uint32_t pad_to_wii(uint32_t k)
{
    uint32_t b = 0;
    if (pad_quit(k)) return 0;                       /* stop chord: not + and - in the game */
    const int r = !!(k & (PAD_DRIGHT | PAD_CRIGHT)), l = !!(k & (PAD_DLEFT | PAD_CLEFT));
    const int u = !!(k & (PAD_DUP | PAD_CUP)), d = !!(k & (PAD_DDOWN | PAD_CDOWN));
    if (r && !l) b |= WPAD_BUTTON_DOWN;              /* opposite directions together (D-pad + circle pad): neither */
    if (l && !r) b |= WPAD_BUTTON_UP;
    if (u && !d) b |= WPAD_BUTTON_RIGHT;
    if (d && !u) b |= WPAD_BUTTON_LEFT;
    if (k & (PAD_A | PAD_B)) b |= WPAD_BUTTON_2;
    if (k & (PAD_X | PAD_Y)) b |= WPAD_BUTTON_1;
    if (k & PAD_L) b |= WPAD_BUTTON_A;
    if (k & PAD_ZL) b |= WPAD_BUTTON_B;
    if (k & PAD_START) b |= WPAD_BUTTON_PLUS;
    if (k & PAD_SELECT) b |= WPAD_BUTTON_MINUS;
    if (k & (PAD_R | PAD_ZR)) b |= WII_INPUT_SHAKE;
    return b;
}
#endif
