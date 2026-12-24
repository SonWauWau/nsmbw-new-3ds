/* wii_efb_map.h against an EFB of single pixels: random draws, clears, questions. What the map says must be true; and it must know
 * the cases it is there for. */
#include <stdio.h>
#include <stdlib.h>
#include "wii_efb_map.h"
static uint32_t px[EFB_MAP_H][EFB_MAP_W];
static unsigned rs = 1;
static unsigned rnd(unsigned n) { rs = rs * 1103515245u + 12345u; return (rs >> 8) % n; }
int main(void)
{
    static EfbMap m;
    unsigned bad = 0, asked = 0, yes = 0, next = 1000;
    for (int round = 0; round < 60; round++) {
        efb_map_none(&m);
        for (int y = 0; y < EFB_MAP_H; y++) for (int x = 0; x < EFB_MAP_W; x++) px[y][x] = 500 + (unsigned)(x ^ y);
        for (int i = 0; i < 120; i++) {
            int x, y, w, h;
            switch (rnd(4)) {
            case 0: x = 0; y = 0; w = 640; h = 456; break;
            case 1: x = 32 * (int)rnd(20); y = 456 + 32 * (int)rnd(2); w = h = 32; break;
            case 2: x = 32 * (int)rnd(20); y = 8 * (int)rnd(66); w = 32 * (1 + (int)rnd(6)); h = 8 * (1 + (int)rnd(20)); break;
            default: x = (int)rnd(700) - 30; y = (int)rnd(560) - 20; w = 1 + (int)rnd(200); h = 1 + (int)rnd(200); break;
            }
            const unsigned what = rnd(8);
            if (what < 2) {                      /* a draw: any pixels in it */
                efb_map_drawn(&m, EFB_RGB, x, y, w, h);
                for (int k = 0; k < 20; k++) { const int a = x + (int)rnd((unsigned)w), b = y + (int)rnd((unsigned)h); if (a >= 0 && b >= 0 && a < EFB_MAP_W && b < EFB_MAP_H) px[b][a] = next++; }
                if (x >= 0 && y >= 0 && x < EFB_MAP_W && y < EFB_MAP_H) px[y][x] = next++;       /* its corners too */
                if (x + w - 1 >= 0 && y + h - 1 >= 0 && x + w - 1 < EFB_MAP_W && y + h - 1 < EFB_MAP_H) px[y + h - 1][x + w - 1] = next++;
            } else if (what < 5) {
                const uint32_t v = rnd(3) ? 7 : 8 + rnd(3);
                efb_map_cleared(&m, EFB_RGB, x, y, w, h, v);
                for (int b = y; b < y + h; b++) for (int a = x; a < x + w; a++) if (a >= 0 && b >= 0 && a < EFB_MAP_W && b < EFB_MAP_H) px[b][a] = v;
            } else {
                uint32_t v = 0;
                const int k = efb_map_holds(&m, EFB_RGB, x, y, w, h, &v);
                asked++; yes += (unsigned)k;
                int r4[4] = {0, 0, 0, 0};
                const int some = efb_map_rest(&m, EFB_RGB, x, y, w, h, 7, r4);
                for (int b = y; b < y + h; b++) for (int a = x; a < x + w; a++)
                    if (a >= 0 && b >= 0 && a < EFB_MAP_W && b < EFB_MAP_H && px[b][a] != 7 && !(some && a >= r4[0] && b >= r4[1] && a < r4[2] && b < r4[3])) { bad++; b = 9999; break; }
                if (k) for (int b = y; b < y + h && !(bad & 1); b++) for (int a = x; a < x + w; a++) if (px[b][a] != v) { printf("wrong: %d %d %dx%d says %u, pixel %d %d is %u\n", x, y, w, h, v, a, b, px[b][a]); bad++; break; }
            }
        }
    }
    unsigned miss = 0; uint32_t v = 0;
    #define NEED(c) do { if (!(c)) { printf("not known: %s (line %d)\n", #c, __LINE__); miss++; } } while (0)
    efb_map_none(&m);
    NEED(!efb_map_holds(&m, EFB_RGB, 0, 0, 32, 32, &v));
    efb_map_cleared(&m, EFB_RGB, 0, 0, 640, 456, 0); efb_map_cleared(&m, EFB_RGB, 0, 456, 32, 32, 0); efb_map_cleared(&m, EFB_Z, 0, 0, 640, 456, 0xFFFFFF);
    NEED(efb_map_holds(&m, EFB_RGB, 0, 0, 640, 456, &v) && v == 0);
    NEED(efb_map_holds(&m, EFB_Z, 0, 0, 640, 456, &v) && v == 0xFFFFFF);
    NEED(!efb_map_holds(&m, EFB_A, 0, 0, 640, 456, &v));
    NEED(!efb_map_holds(&m, EFB_RGB, 0, 456, 64, 32, &v));
    efb_map_drawn(&m, EFB_RGB, 0, 456, 32, 32);
    NEED(efb_map_holds(&m, EFB_RGB, 0, 0, 640, 456, &v) && !efb_map_holds(&m, EFB_RGB, 0, 456, 32, 32, &v));
    int r[4];
    efb_map_drawn(&m, EFB_Z, 200, 300, 30, 60);
    NEED(efb_map_rest(&m, EFB_Z, 0, 0, 640, 456, 0xFFFFFF, r) && r[0] == 192 && r[1] == 296 && r[2] == 256 && r[3] == 360);
    NEED(!efb_map_rest(&m, EFB_RGB, 0, 0, 640, 456, 0, r));
    NEED(efb_map_rest(&m, EFB_RGB, 0, 0, 640, 456, 1, r) && r[0] == 0 && r[1] == 0 && r[2] == 640 && r[3] == 456);
    /* two values at a time: the picture's alpha 255, the light maps' 0 */
    for (int i = 0; i < 3; i++) { efb_map_cleared(&m, EFB_A, 0, 0, 640, 456, 255); for (int k = 0; k < 20; k++) efb_map_cleared(&m, EFB_A, 32 * k, 456, 32, 32, 0); }
    NEED(efb_map_holds(&m, EFB_A, 0, 0, 640, 456, &v) && v == 255);
    NEED(efb_map_holds(&m, EFB_A, 0, 456, 640, 32, &v) && v == 0);
    NEED(!efb_map_holds(&m, EFB_A, 0, 448, 640, 16, &v));
    efb_map_drawn(&m, EFB_RGB, 0, 0, 640, 456);
    NEED(!efb_map_holds(&m, EFB_RGB, 0, 0, 640, 456, &v));
    printf("wii_efb_map: %u questions, %u known, %u wrong, %u not known that should be\n", asked, yes, bad, miss);
    return bad || miss || yes < 100;
}
