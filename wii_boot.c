#include "wii_boot.h"
#include "wii_mem.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void wii_boot_lowmem(const char* game_id)
{
    uint32_t a;
    for (a = 0x80000000u; a < 0x80004000u; a += 4) wii_store_u32(a, 0);

    for (a = 0; a < 6 && game_id && game_id[a]; a++) wii_store_u8(0x80000000u + a, (uint8_t)game_id[a]);
    wii_store_u8 (0x80000006u, 0);              /* disc number */
    wii_store_u8 (0x80000007u, 0);              /* disc version */
    wii_store_u32(0x80000018u, 0x5D1C9EA3u);    /* Wii disc magic */
    wii_store_u32(0x8000001Cu, 0);              /* GameCube disc magic */
    wii_store_u32(0x80000020u, 0x0D15EA5Eu);    /* boot kind: normal */
    wii_store_u32(0x80000024u, 1);
    wii_store_u32(0x80000028u, WII_MEM1_SIZE);  /* physical MEM1 size */
    wii_store_u32(0x8000002Cu, 0x00000023u);    /* console type: retail RVL */
    wii_store_u32(0x80000030u, 0);              /* arena lo: 0 = use the linker's __ArenaLo */
    wii_store_u32(0x80000034u, 0x817FEC60u);    /* arena hi */
    wii_store_u32(0x800000F0u, WII_MEM1_SIZE);  /* simulated memory size */
    wii_store_u32(0x800000F4u, 0);              /* BI2 pointer, see header */
    wii_store_u32(0x800000F8u, 243000000u);     /* bus clock */
    wii_store_u32(0x800000FCu, 729000000u);     /* CPU clock */

    wii_store_u32(0x800030D8u, 0xFFFFFFFFu);
    wii_store_u16(0x800030E0u, 0);              /* PADInit */
    wii_store_u16(0x800030E6u, 0x8201u);        /* console type flags */
    wii_store_u32(0x80003100u, WII_MEM1_SIZE);  /* MEM1 size (BAT) */
    wii_store_u32(0x80003104u, WII_MEM1_SIZE);  /* MEM1 simulated size */
    wii_store_u32(0x8000310Cu, 0);
    wii_store_u32(0x80003110u, 0x8179D500u);    /* MEM1 arena end (IOS reserves above) */
    wii_store_u32(0x80003118u, WII_MEM2_HW_SIZE);  /* MEM2 size */
    wii_store_u32(0x8000311Cu, WII_MEM2_HW_SIZE);  /* MEM2 simulated size */
    wii_store_u32(0x80003120u, WII_MEM2_BASE + 0x03400000u);    /* MEM2 end usable by PPC */
    wii_store_u32(0x80003124u, WII_MEM2_BASE + 0x00000800u);    /* MEM2 arena lo */
    wii_store_u32(0x80003128u, WII_MEM2_BASE + 0x033E0000u);    /* MEM2 arena hi */
    wii_store_u32(0x80003130u, WII_MEM2_BASE + 0x033E0000u);    /* IOS heap lo */
    wii_store_u32(0x80003134u, WII_MEM2_BASE + 0x03400000u);    /* IOS heap hi */
    wii_store_u32(0x80003138u, 0x00000012u);    /* hollywood revision */
    wii_store_u32(0x80003140u, 0x00090204u);    /* IOS version (IOS9 v2.4, as Dolphin) */
    wii_store_u32(0x80003144u, 0x00062507u);    /* IOS build date */
    wii_store_u32(0x80003158u, 0x0000FF16u);    /* DDR vendor */
    wii_store_u8 (0x8000315Cu, 0x80);
    wii_store_u16(0x8000315Eu, 0x0113u);        /* apploader version */
    wii_store_u32(0x80003184u, 0x80000000u);    /* game ID address */
    wii_store_u32(0x80003188u, 0x00090204u);    /* expected IOS */
    /* 0x80003180: first 4 chars of the game ID */
    for (a = 0; a < 4 && game_id && game_id[a]; a++) wii_store_u8(0x80003180u + a, (uint8_t)game_id[a]);
}

uint8_t* wii_boot_read_file(const char* path, size_t* size)
{
    FILE* f = fopen(path, "rb");
    long n;
    uint8_t* buf;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    buf = (uint8_t*)malloc(n ? (size_t)n : 1);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); fclose(f); return NULL; }
    fclose(f);
    *size = (size_t)n;
    return buf;
}

WiiDolError wii_boot_load_dol(const char* path, WiiDol* out)
{
    size_t n = 0;
    uint8_t* file = wii_boot_read_file(path, &n);
    WiiDolError e;
    if (!file) return WII_DOL_ERR_TOO_SMALL;
    e = wii_dol_parse(file, n, out);
    if (e == WII_DOL_OK) e = wii_dol_load(out, file, n);
    free(file);
    return e;
}
