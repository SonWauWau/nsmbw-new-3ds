#include "wii_rel.h"
#include "wii_mem.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
int main(void)
{
    uint8_t* m1 = calloc(1, WII_MEM1_MAP_SIZE); uint8_t* m2 = calloc(1, WII_MEM2_SIZE); uint8_t img[256]; int i;
    wii_mem_init(m1, m2);
    for (i = 0; i < 256; i++) img[i] = (uint8_t)i;
    memset(m2 + 0x100000, 0xEE, 64);
    CHECK(wii_rel_install(img, 256, 0x80800000u, 0x90100000u, 64));
    CHECK(memcmp(m1 + 0x800000, img, 256) == 0 && m1[0x800100] == 0);
    CHECK(m2[0x100000] == 0 && m2[0x10003F] == 0);
    CHECK(wii_load_u32(0x80800004u) == 0x04050607u);
    CHECK(!wii_rel_install(img, 256, 0x81DFFF80u, 0x90100000u, 64));   /* runs past module RAM */
    CHECK(wii_rel_install(img, 256, 0x81800000u, 0x81800100u, 64));    /* module RAM (prelinked RELs) */
    CHECK(memcmp(m1 + WII_MEM1_SIZE, img, 256) == 0 && wii_load_u32(0x81800004u) == 0x04050607u);
    CHECK(!wii_rel_install(img, 16, 0x80800000u, 0x88000000u, 64));    /* bss in the gap */
    CHECK(wii_rel_install(img, 0, 0, 0x90200000u, 0));                 /* nothing to do is fine */
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
