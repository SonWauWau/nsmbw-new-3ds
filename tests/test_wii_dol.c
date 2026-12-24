#include "wii_dol.h"
#include "wii_mem.h"
#include <stdio.h>
#include <stdlib.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static void put32(uint8_t* p, uint32_t v) { p[0]=(uint8_t)(v>>24); p[1]=(uint8_t)(v>>16); p[2]=(uint8_t)(v>>8); p[3]=(uint8_t)v; }

typedef struct { uint8_t buf[0x400]; size_t len; } Dol;

static void dol_set(Dol* d, int slot, uint32_t off, uint32_t addr, uint32_t size)
{
    put32(d->buf + 4 * slot, off); put32(d->buf + 0x48 + 4 * slot, addr); put32(d->buf + 0x90 + 4 * slot, size);
}

/* text0: 0x80003100 size 0x20 @ file 0x100; data0 (slot 7): 0x80003200 size 0x10 @ file 0x120; bss 0x80003300 size 0x40 */
static void make_good(Dol* d)
{
    int i;
    memset(d, 0, sizeof(*d));
    d->len = 0x200;
    for (i = 0; i < 0x20; i++) d->buf[0x100 + i] = (uint8_t)(0xA0 + i);   /* text payload */
    for (i = 0; i < 0x10; i++) d->buf[0x120 + i] = (uint8_t)(0x10 + i);   /* data payload */
    dol_set(d, 0, 0x100, 0x80003100, 0x20);
    dol_set(d, 7, 0x120, 0x80003200, 0x10);
    put32(d->buf + 0xD8, 0x80003300); put32(d->buf + 0xDC, 0x40);
    put32(d->buf + 0xE0, 0x80003104);
}

int main(void)
{
    uint8_t* m1 = (uint8_t*)calloc(1, WII_MEM1_MAP_SIZE);
    uint8_t* m2 = (uint8_t*)calloc(1, WII_MEM2_SIZE);
    Dol d; WiiDol dol; int i;
    wii_mem_init(m1, m2);

    /* good file */
    make_good(&d);
    CHECK(wii_dol_parse(d.buf, d.len, &dol) == WII_DOL_OK);
    CHECK(dol.section_count == 2);
    CHECK(dol.sections[0].is_text && dol.sections[0].address == 0x80003100 && dol.sections[0].size == 0x20 && dol.sections[0].index == 0);
    CHECK(!dol.sections[1].is_text && dol.sections[1].index == 7);
    CHECK(dol.entry_point == 0x80003104);
    CHECK(dol.bss_address == 0x80003300 && dol.bss_size == 0x40);
    CHECK(dol.text_start == 0x80003100 && dol.text_end == 0x80003120);

    /* load: pre-dirty BSS to prove it gets zeroed */
    memset(m1 + 0x3300, 0xFF, 0x40);
    CHECK(wii_dol_load(&dol, d.buf, d.len) == WII_DOL_OK);
    CHECK(m1[0x3100] == 0xA0 && m1[0x311F] == 0xBF);
    CHECK(wii_load_u32(0x80003100) == 0xA0A1A2A3u);        /* guest view is big-endian */
    CHECK(m1[0x3200] == 0x10 && m1[0x320F] == 0x1F);
    for (i = 0; i < 0x40; i++) if (m1[0x3300 + i] != 0) break;
    CHECK(i == 0x40);
    CHECK(m1[0x3340] == 0xFF || m1[0x3340] == 0);           /* byte after BSS untouched */

    /* MEM2 section works too */
    make_good(&d);
    dol_set(&d, 8, 0x120, 0x90000000, 0x10);
    CHECK(wii_dol_parse(d.buf, d.len, &dol) == WII_DOL_OK && dol.section_count == 3);
    CHECK(wii_dol_load(&dol, d.buf, d.len) == WII_DOL_OK);
    CHECK(m2[0] == 0x10);

    /* errors */
    make_good(&d); CHECK(wii_dol_parse(d.buf, 0xFF, &dol) == WII_DOL_ERR_TOO_SMALL);
    make_good(&d); CHECK(wii_dol_parse(d.buf, 0x110, &dol) == WII_DOL_ERR_SECTION_IN_FILE);      /* truncated */
    make_good(&d); dol_set(&d, 0, 0x80, 0x80003100, 0x20);
    CHECK(wii_dol_parse(d.buf, d.len, &dol) == WII_DOL_ERR_SECTION_IN_FILE);                     /* offset in header */
    make_good(&d); dol_set(&d, 0, 0x100, 0x81800000, 0x20);
    CHECK(wii_dol_parse(d.buf, d.len, &dol) == WII_DOL_ERR_SECTION_ADDRESS);                     /* past MEM1 */
    make_good(&d); dol_set(&d, 7, 0x120, 0x817FFFF8, 0x10);
    CHECK(wii_dol_parse(d.buf, d.len, &dol) == WII_DOL_ERR_SECTION_ADDRESS);                     /* straddles end */
    make_good(&d); dol_set(&d, 7, 0x120, 0x80003110, 0x10);
    CHECK(wii_dol_parse(d.buf, d.len, &dol) == WII_DOL_ERR_SECTION_OVERLAP);
    make_good(&d); put32(d.buf + 0xD8, 0x80003110);
    CHECK(wii_dol_parse(d.buf, d.len, &dol) == WII_DOL_OK); /* BSS spanning sdata is legal */
    make_good(&d); put32(d.buf + 0xD8, 0x88000000);
    CHECK(wii_dol_parse(d.buf, d.len, &dol) == WII_DOL_ERR_BSS_ADDRESS);
    make_good(&d); put32(d.buf + 0xE0, 0x80003200);                                              /* entry in data */
    CHECK(wii_dol_parse(d.buf, d.len, &dol) == WII_DOL_ERR_ENTRY);
    make_good(&d); put32(d.buf + 0xE0, 0x80003102);                                              /* unaligned entry */
    CHECK(wii_dol_parse(d.buf, d.len, &dol) == WII_DOL_ERR_ENTRY);
    make_good(&d); dol_set(&d, 0, 0x100, 0x80003101, 0x20);
    CHECK(wii_dol_parse(d.buf, d.len, &dol) == WII_DOL_ERR_MISALIGNED);
    make_good(&d); dol_set(&d, 0, 0, 0, 0); dol_set(&d, 7, 0, 0, 0);
    CHECK(wii_dol_parse(d.buf, d.len, &dol) == WII_DOL_ERR_NO_SECTIONS);
    make_good(&d); dol_set(&d, 0, 0xFFFFFFF0u, 0x80003100, 0x20);                                /* offset+size overflow */
    CHECK(wii_dol_parse(d.buf, d.len, &dol) == WII_DOL_ERR_SECTION_IN_FILE);
    make_good(&d); dol_set(&d, 0, 0x100, 0x80003100, 0xFFFFFFF0u);                               /* huge size */
    CHECK(wii_dol_parse(d.buf, d.len, &dol) == WII_DOL_ERR_SECTION_IN_FILE);

    printf("%d checks, %d failed\n", checks, fails);
    free(m1); free(m2);
    return fails ? 1 : 0;
}
