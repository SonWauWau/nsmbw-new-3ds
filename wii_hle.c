#define _POSIX_C_SOURCE 199309L
#include "wii_hle.h"
#include "wii_mem.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

uint32_t wii_msr = 0x00002032u;     /* FP, IR, DR, RI set; EE clear, like after OSInit */
uint32_t wii_spr[1024];
uint32_t wii_sr[16];

unsigned long long wii_timebase_reads;

static uint64_t default_timebase(void)
{
    wii_timebase_reads++;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 60750000ull + (uint64_t)ts.tv_nsec * 60750000ull / 1000000000ull;
}
static void default_sc(void) { fprintf(stderr, "wii: sc executed, OS syscall must be HLE'd\n"); abort(); }
static void default_dma_error(uint32_t mem, uint32_t lc, uint32_t bytes, int to_lc)
{
    fprintf(stderr, "wii: bad locked-cache DMA mem=0x%08X lc=0x%08X bytes=0x%X %s\n", mem, lc, bytes, to_lc ? "to LC" : "from LC");
    abort();
}
uint64_t (*wii_timebase_hook)(void) = default_timebase;
void (*wii_sc_hook)(void) = default_sc;
void (*wii_dma_error_hook)(uint32_t, uint32_t, uint32_t, int) = default_dma_error;
void (*wii_dma_store_hook)(uint32_t, uint32_t);

uint32_t wii_mfspr(uint32_t spr)
{
    spr &= 1023;
    if (spr == WII_SPR_HID2) return wii_spr[spr] & ~0x0F000000u;   /* DMA queue length: DMA is instant, always 0 */
    if (spr == 268) return (uint32_t)wii_timebase();               /* TBL/TBU via mfspr */
    if (spr == 269) return (uint32_t)(wii_timebase() >> 32);
    return wii_spr[spr];
}

/* DMAU: [31:5] memory address, [4:0] length high bits.
 * DMAL: [31:5] locked-cache address, [4] LD (1 = memory -> cache), [3:2] length low bits,
 *       [1] T (trigger), [0] F (flush queue). Length is in 32-byte lines, 0 means 128. */
static void run_dma(uint32_t dmau, uint32_t dmal)
{
    uint32_t mem = dmau & ~31u, lc = dmal & ~31u;
    uint32_t lines = ((dmau & 0x1Fu) << 2) | ((dmal >> 2) & 3u);
    uint32_t bytes = (lines ? lines : 128u) * 32u;
    int to_lc = (dmal >> 4) & 1;
    uint8_t* m = wii_translate(mem, bytes);
    uint8_t* c = wii_translate(lc, bytes);
    int is_lc = (lc & 0xF0000000u) == (WII_LC_BASE & 0xF0000000u);
#ifdef WII_FLAT_RAM
    is_lc |= lc - WII_LC_ALIAS < WII_LC_SIZE;
#endif
    if (!m || !c || !is_lc) { wii_dma_error_hook(mem, lc, bytes, to_lc); return; }
    if (to_lc) { memmove(c, m, bytes); return; }
    memmove(m, c, bytes);
    if (wii_dma_store_hook) wii_dma_store_hook(mem, bytes);
}

void wii_mtspr(uint32_t spr, uint32_t value)
{
    spr &= 1023;
    if (spr == WII_SPR_DMAL && (value & 2u)) {
        run_dma(wii_spr[WII_SPR_DMAU], value);
        value &= ~3u;                          /* finished instantly: trigger and flush read back as 0 */
    }
    wii_spr[spr] = value;
}
