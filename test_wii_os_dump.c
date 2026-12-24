/* Thread dump on a synthetic OSThread list (layout from wii_os_dump.c, read from the game's SDK code). */
#include "wii_os_dump.h"
#include "wii_mem.h"
#include <stdio.h>
#include <string.h>
static uint8_t m1[WII_MEM1_MAP_SIZE], m2[64u << 20];
static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static const char* name(uint32_t a) { static char b[32]; snprintf(b, sizeof b, "fn%X", a); return b; }
int main(void)
{
    char out[4096] = {0};
    FILE* f = fmemopen(out, sizeof out - 1, "w");
    const uint32_t t1 = 0x80100000u, t2 = 0x80101000u, sp = 0x80200000u;
    wii_mem_init(m1, m2);
    wii_store_u32(0x800000DCu, t1); wii_store_u32(0x800000E4u, t2);
    wii_store_u16(t1 + 0x2C8, 4); wii_store_u32(t1 + 0x2D0, 16); wii_store_u32(t1 + 0x2DC, 0x8042A848u);
    wii_store_u32(t1 + 0x198, 0x801B4FA0u); wii_store_u32(t1 + 4, sp);
    wii_store_u32(sp, sp + 0x20); wii_store_u32(sp + 0x24, 0x801BCD18u);             /* one frame, then chain ends */
    wii_store_u32(t1 + 0x2FC, t2);
    wii_store_u16(t2 + 0x2C8, 2); wii_store_u32(t2 + 0x2CC, 1);
    wii_store_u32(0x80003040u + 24 * 4, 0x801BBBD0u);
    wii_os_dump_threads(f, name);
    fclose(f);
    printf("%s", out);
    CHECK(strstr(out, "thread 0x80100000 state 4 (waiting) suspend 0 prio 16 queue 0x8042A848  saved pc fn801B4FA0") != 0);
    CHECK(strstr(out, "stack: fn801BCD18\n") != 0);
    CHECK(strstr(out, "thread 0x80101000 [current] state 2 (running) suspend 1") != 0);
    CHECK(strstr(out, "[24] fn801BBBD0") != 0 && !strstr(out, "[23]"));
    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
