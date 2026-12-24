/*
 * wii_hle.h - CPU-level state the recompiled code touches outside the PPC register file:
 * MSR, the Broadway SPRs XenonRecomp does not model, the time base, and locked-cache DMA.
 */
#ifndef WII_HLE_H
#define WII_HLE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WII_SPR_HID2 920u
#define WII_SPR_DMAU 922u
#define WII_SPR_DMAL 923u

extern uint32_t wii_msr;            /* mfmsr/mtmsr; OSDisableInterrupts flips EE (0x8000) */
extern uint32_t wii_spr[1024];      /* everything except XER/LR/CTR (XenonRecomp) and GQRs (context) */
extern uint32_t wii_sr[16];         /* segment registers (mfsr/mtsr); only stored, translation is fixed */

uint32_t wii_mfspr(uint32_t spr);
void     wii_mtspr(uint32_t spr, uint32_t value);   /* DMAL with the trigger bit runs the DMA immediately */

/* Time base, 60.75 MHz on Wii. Default hook counts from the host monotonic clock. */
extern uint64_t (*wii_timebase_hook)(void);
extern unsigned long long wii_timebase_reads;   /* calls of the default hook (a host clock read each; an SVC on 3DS) */
static inline uint64_t wii_timebase(void) { return wii_timebase_hook(); }

/* `sc` and DMA errors. Defaults print and abort. */
extern void (*wii_sc_hook)(void);
extern void (*wii_dma_error_hook)(uint32_t mem, uint32_t lc, uint32_t bytes, int to_lc);
/* after a DMA from the locked cache wrote [mem, mem + bytes) (NULL: nobody asks) */
extern void (*wii_dma_store_hook)(uint32_t mem, uint32_t bytes);
static inline void wii_hle_sc(void) { wii_sc_hook(); }

#ifdef __cplusplus
}
#endif
#endif
