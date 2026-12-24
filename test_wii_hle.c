#include "wii_hle.h"
#include "wii_mem.h"
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static jmp_buf jb; static int dma_errors, scs;
static void on_dma_err(uint32_t m, uint32_t l, uint32_t b, int t) { (void)m; (void)l; (void)b; (void)t; dma_errors++; longjmp(jb, 1); }
static void on_sc(void) { scs++; }
static uint64_t tb(void) { return 0xAABBCCDD11223344ull; }
/* encode exactly like the SDK's LCLoadBlocks/LCStoreBlocks: DMAU = mem | (lines >> 2), DMAL = lc | LD<<4 | (lines & 3)<<2 | T<<1 */
static void dma(uint32_t mem, uint32_t lc, uint32_t lines, int to_lc)
{
    wii_mtspr(WII_SPR_DMAU, (mem & ~31u) | ((lines >> 2) & 0x1F));
    wii_mtspr(WII_SPR_DMAL, (lc & ~31u) | ((uint32_t)to_lc << 4) | ((lines & 3) << 2) | 2u);
}
static unsigned stores; static uint32_t store_addr, store_len; static uint8_t store_saw; static const uint8_t* seen_byte;
static void on_store(uint32_t a, uint32_t n) { stores++; store_addr = a; store_len = n; store_saw = *seen_byte; }
int main(void)
{
    uint8_t* m1 = calloc(1, WII_MEM1_MAP_SIZE); uint8_t* m2 = calloc(1, WII_MEM2_SIZE); int i;
    wii_mem_init(m1, m2); wii_dma_error_hook = on_dma_err; wii_sc_hook = on_sc; wii_timebase_hook = tb;
    for (i = 0; i < 0x4000; i++) m1[0x100000 + i] = (uint8_t)(i * 13 + 7);
    dma(0x80100000u, 0xE0000000u, 5, 1);                                   /* 5 lines = 160 bytes into LC */
    CHECK(memcmp(wii_lc, m1 + 0x100000, 160) == 0 && wii_lc[160] == 0);
    CHECK((wii_mfspr(WII_SPR_DMAL) & 3u) == 0);                          /* trigger reads back clear */
    dma(0x80100000u, 0xE0001000u, 0, 1);                                   /* 0 lines means 128 = 4 KB */
    CHECK(memcmp(wii_lc + 0x1000, m1 + 0x100000, 4096) == 0);
    memset(wii_lc + 0x2000, 0x5A, 64);
    dma(0x90000040u, 0xE0002000u, 2, 0);                                   /* LC -> MEM2, 64 bytes */
    CHECK(m2[0x40] == 0x5A && m2[0x7F] == 0x5A && m2[0x80] == 0);
    /* stores to RAM are reported after the bytes are there (vertex cache, wii_gx_touch); loads and failed ones are not */
    wii_dma_store_hook = on_store; seen_byte = &m2[0x100];
    memset(wii_lc + 0x2000, 0x77, 64);
    dma(0x90000100u, 0xE0002000u, 2, 0);
    CHECK(stores == 1 && store_addr == 0x90000100u && store_len == 64 && store_saw == 0x77);
    dma(0x80100000u, 0xE0000000u, 5, 1); CHECK(stores == 1);
    wii_dma_store_hook = 0;
    dma(0x80100000u, 0xE0000000u, 127, 1);                                 /* 127 lines: needs both length fields */
    CHECK(memcmp(wii_lc, m1 + 0x100000, 127 * 32) == 0);
    wii_mtspr(WII_SPR_DMAL, 0xE0003000u | 0x10u);                          /* no trigger bit: nothing happens */
    CHECK(wii_mfspr(WII_SPR_DMAL) == (0xE0003000u | 0x10u));
    if (!setjmp(jb)) { dma(0x80100000u, 0xE0003FE0u, 2, 1); CHECK(0); }    /* runs past the 16 KB LC */
    CHECK(dma_errors == 1);
    if (!setjmp(jb)) { dma(0x80100000u, 0x80200000u, 1, 1); CHECK(0); }    /* "LC" address is plain RAM */
    CHECK(dma_errors == 2);
    wii_mtspr(WII_SPR_HID2, 0xFFFFFFFFu); CHECK(wii_mfspr(WII_SPR_HID2) == 0xF0FFFFFFu);  /* DMAQL always 0 */
    wii_mtspr(272, 0x12345678u); CHECK(wii_mfspr(272) == 0x12345678u);
    CHECK(wii_mfspr(268) == 0x11223344u && wii_mfspr(269) == 0xAABBCCDDu && wii_timebase() == 0xAABBCCDD11223344ull);
    wii_hle_sc(); CHECK(scs == 1);
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
