/*
 * wii_mem.h - Wii (Broadway) guest memory map for a static recompiler runtime.
 *
 * Why this exists: XenonRecomp assumes a flat 4 GB host mapping (host = base + guest).
 * The 3DS is 32-bit with ~100 MB usable, so that is impossible. Here every guest access
 * is translated into two small buffers (MEM1 24 MB, MEM2 64 MB) instead.
 *
 * Guest address layout (Wii):
 *   0x80000000 - 0x817FFFFF  MEM1 cached      (phys 0x00000000)
 *   0x81800000 - 0x81DFFFFF  module RAM (NOT on a Wii): prelinked REL modules (rel_prelink) live here, in
 *                            branch range (+-32 MB) of main.dol's code. Same buffer as MEM1, right after it.
 *                            The game is told MEM1 is 24 MB (wii_boot.c), so no guest allocator uses it.
 *   0xC0000000 - 0xC17FFFFF  MEM1 uncached    (phys 0x00000000)
 *   0x90000000 - 0x93FFFFFF  MEM2 cached      (phys 0x10000000)
 *   0xD0000000 - 0xD3FFFFFF  MEM2 uncached    (phys 0x10000000)
 *   0xCC000000 - 0xCCFFFFFF  hardware regs (MMIO), incl. GX write-gather pipe 0xCC008000
 *   0xCD000000 - 0xCDFFFFFF  Hollywood regs (MMIO): IPC mailbox to IOS at 0xCD000000, GPIO, etc.
 *   0x00000000 - 0x017FFFFF  physical MEM1 (used by some code in real mode)
 *   0xE0000000 - 0xE0003FFF  locked L1 data cache (16 KB scratchpad, dcbz_l / LC DMA)
 *
 * All guest values are BIG-endian in memory; loads/stores byte-swap to/from host order.
 * Plain C99, works in C and C++. No unaligned host accesses (memcpy based), safe on ARM11.
 */
#ifndef WII_MEM_H
#define WII_MEM_H

#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WII_MEM1_SIZE   0x01800000u   /* 24 MB, what the game sees */
#define WII_MODRAM_SIZE 0x00600000u   /* 6 MB module RAM at phys 0x01800000 (guest 0x81800000) */
#define WII_MODRAM_BASE 0x81800000u
#define WII_MEM1_MAP_SIZE (WII_MEM1_SIZE + WII_MODRAM_SIZE)   /* size of the wii_mem1 buffer */
/* MEM2 backed by host RAM: 52 MB = what the PPC may use (0x80003120 "MEM2 end usable by PPC" = 0x93400000; the top
 * 12 MB belong to IOS on a real Wii and the game never touches them). Was 64 MB until 2026-12-14: the first New 2DS XL
 * runs showed the application heap ends at 0x0E000000 on hardware (96 MB, svcControlMemory OUT_OF_RANGE above),
 * and guest RAM must fit in it. An access above 0x93400000 is now a fault (stops the run, never silent). */
#define WII_MEM2_SIZE   0x03400000u
#define WII_LC_BASE     0xE0000000u   /* locked cache, checked on the raw guest address */
#define WII_LC_SIZE     0x00004000u
#define WII_MEM2_HW_SIZE 0x04000000u  /* the Wii's real MEM2 size, for the OS globals */
/*
 * WII_FLAT_RAM (2026-12-20, 3DS speed; only with ppc_opt/, see tools/ppc_opt.py): the game learns where MEM2 is from low
 * memory (0x80003120..34, wii_boot.c), and no game code depends on 0x90000000 (checked: the 7 functions that contain the
 * constant set BATs, clear a boot range or count statistics). So MEM2 starts right behind the module RAM, at guest
 * 0x81E00000, all guest RAM is one 82 MB block, and it sits at a fixed host address: guest address + constant = host
 * address. wii_fast.h uses that; wii_translate below (hardware registers, locked cache, 0xC0000000 mirror) stays valid.
 */
#ifdef WII_FLAT_RAM
#define WII_MEM2_PHYS   WII_MEM1_MAP_SIZE
#  ifdef __3DS__
#    define WII_HOST_BIAS 0x88000000u               /* 0x80000000 -> 0x08000000, the start of the application heap */
#  else
#    define WII_HOST_BIAS 0x0000600000000000ull     /* the launcher reserves 4 GB here: anything but RAM is a SIGSEGV */
#  endif
#  define WII_FLAT_PTR(a) ((uint8_t*)(uintptr_t)(WII_HOST_BIAS + (uint32_t)(a)))
#else
#define WII_MEM2_PHYS   0x10000000u
#endif
/* The locked cache sits behind MEM2 in the same block; ppc_opt.py replaces 0xE0000000 by WII_LC_ALIAS in the five library
 * functions that use it (801AC5D0 801AC6E0 80250230 80250710 8025A520), so matrix code that gets such a pointer needs no test. */
#define WII_LC_ALIAS    (0x80000000u + WII_MEM2_PHYS + WII_MEM2_SIZE)     /* 0x85200000 with WII_FLAT_RAM */
#ifdef WII_FLAT_RAM
#define WII_RAM_SIZE    (WII_MEM1_MAP_SIZE + WII_MEM2_SIZE + WII_LC_SIZE)
#else
#define WII_RAM_SIZE    (WII_MEM1_MAP_SIZE + WII_MEM2_SIZE)
#endif
#define WII_MEM2_BASE   (0x80000000u + WII_MEM2_PHYS)   /* guest address of MEM2 (cached) */
#define WII_MMIO_PHYS   0x0C000000u   /* (0xCC000000 & 0x3FFFFFFF) */
#define WII_MMIO_SIZE   0x02000000u   /* 0x0C000000-0x0DFFFFFF: legacy GC regs + Hollywood */
#define WII_PHYS_MASK   0x3FFFFFFFu   /* strips cached(0x80)/uncached(0xC0) bits */

/* Optional hooks. size is 1, 2, 4 or 8 bytes. value is in HOST order. */
typedef uint64_t (*wii_mmio_load_fn)(uint32_t guest_addr, unsigned size);
typedef void     (*wii_mmio_store_fn)(uint32_t guest_addr, unsigned size, uint64_t value);
typedef void     (*wii_fault_fn)(uint32_t guest_addr, unsigned size, int is_store);

extern uint8_t*          wii_mem1;
extern uint8_t*          wii_mem2;
extern uint8_t*          wii_lc;      /* points at a built-in 16 KB buffer by default */
extern wii_mmio_load_fn  wii_mmio_load_hook;
extern wii_mmio_store_fn wii_mmio_store_hook;
/* GX write-gather pipe: stores to its 32-byte line at 0xCC008000 carry every GX command and vertex the CPU sends
 * (host run to 1-1: ~15000 stores per frame). If set, wii_store_slow hands them here before the generic MMIO
 * hook: one compare instead of the full MMIO dispatch (3DS speed, 2026-12-12). Loads still take the MMIO hook. */
#define WII_WGPIPE_LINE 0xCC008000u
extern wii_mmio_store_fn wii_wgpipe_store_hook;
extern wii_fault_fn      wii_fault_hook;

/* Pass pre-allocated buffers of WII_MEM1_MAP_SIZE / WII_MEM2_SIZE bytes (e.g. from linearAlloc/malloc). */
void wii_mem_init(uint8_t* mem1, uint8_t* mem2);

/* Slow paths (MMIO and invalid addresses). Defined in wii_mem.c. */
uint64_t wii_load_slow (uint32_t addr, unsigned size);
void     wii_store_slow(uint32_t addr, unsigned size, uint64_t value);

/* Returns host pointer for [addr, addr+size) or NULL if it is not plain RAM. */
#ifdef WII_COUNT_REGIONS   /* diagnostic build only: accesses per region (wii_launcher prints them at exit) */
extern unsigned long long wii_region_hits[4];   /* MEM1, MEM2, locked cache, other (MMIO/invalid) */
#  define WII_COUNT_REGION(i) (wii_region_hits[i]++)
#else
#  define WII_COUNT_REGION(i) ((void)0)
#endif
static inline uint8_t* wii_translate(uint32_t addr, uint32_t size)
{
    /* each size test comes first: REGION - size must not wrap (a size over 16 KB passed the locked cache test for
     * every address before 2026-12-13). Constant sizes (the loads and stores) fold them away. */
    uint32_t p = addr & WII_PHYS_MASK;
#ifdef WII_FLAT_RAM
    if (size <= WII_RAM_SIZE && p <= WII_RAM_SIZE - size)
        return WII_COUNT_REGION(p >= WII_MEM2_PHYS), WII_FLAT_PTR(0x80000000u) + p;
    if (size <= WII_LC_SIZE && addr - WII_LC_BASE <= WII_LC_SIZE - size)
        return WII_COUNT_REGION(2), wii_lc + (addr - WII_LC_BASE);
    return WII_COUNT_REGION(3), (uint8_t*)0;
#endif
    if (size <= WII_MEM1_MAP_SIZE && p <= WII_MEM1_MAP_SIZE - size)   /* keep MEM1 first and this test identical to wii_*_hot below */
        return WII_COUNT_REGION(0), wii_mem1 + p;
    uint32_t q = p - WII_MEM2_PHYS;               /* wraps huge if p < MEM2 base */
    if (size <= WII_MEM2_SIZE && q <= WII_MEM2_SIZE - size)
        return WII_COUNT_REGION(1), wii_mem2 + q;
    if (size <= WII_LC_SIZE && addr - WII_LC_BASE <= WII_LC_SIZE - size)
        return WII_COUNT_REGION(2), wii_lc + (addr - WII_LC_BASE);
    return WII_COUNT_REGION(3), (uint8_t*)0;
}

#if defined(__GNUC__) || defined(__clang__)
#  define WII_BSWAP16(x) __builtin_bswap16(x)
#  define WII_BSWAP32(x) __builtin_bswap32(x)
#  define WII_BSWAP64(x) __builtin_bswap64(x)
#else
#  error "need a bswap implementation"
#endif

static inline uint8_t wii_load_u8_inline(uint32_t a)
{
    uint8_t* h = wii_translate(a, 1);
    return h ? *h : (uint8_t)wii_load_slow(a, 1);
}
static inline uint16_t wii_load_u16_inline(uint32_t a)
{
    uint8_t* h = wii_translate(a, 2);
    if (!h) return (uint16_t)wii_load_slow(a, 2);
    uint16_t v; memcpy(&v, h, 2); return WII_BSWAP16(v);
}
static inline uint32_t wii_load_u32_inline(uint32_t a)
{
    uint8_t* h = wii_translate(a, 4);
    if (!h) return (uint32_t)wii_load_slow(a, 4);
    uint32_t v; memcpy(&v, h, 4); return WII_BSWAP32(v);
}
static inline uint64_t wii_load_u64_inline(uint32_t a)
{
    uint8_t* h = wii_translate(a, 8);
    if (!h) return wii_load_slow(a, 8);
    uint64_t v; memcpy(&v, h, 8); return WII_BSWAP64(v);
}
static inline void wii_store_u8_inline(uint32_t a, uint8_t v)
{
    uint8_t* h = wii_translate(a, 1);
    if (h) *h = v; else wii_store_slow(a, 1, v);
}
static inline void wii_store_u16_inline(uint32_t a, uint16_t v)
{
    uint8_t* h = wii_translate(a, 2);
    if (!h) { wii_store_slow(a, 2, v); return; }
    v = WII_BSWAP16(v); memcpy(h, &v, 2);
}
static inline void wii_store_u32_inline(uint32_t a, uint32_t v)
{
    uint8_t* h = wii_translate(a, 4);
    if (!h) { wii_store_slow(a, 4, v); return; }
    v = WII_BSWAP32(v); memcpy(h, &v, 4);
}
static inline void wii_store_u64_inline(uint32_t a, uint64_t v)
{
    uint8_t* h = wii_translate(a, 8);
    if (!h) { wii_store_slow(a, 8, v); return; }
    v = WII_BSWAP64(v); memcpy(h, &v, 8);
}

/*
 * Out of line by default (2026-12-12, HANDOFF item 13): inlined, every guest load/store expanded to three range
 * checks + a slow-path call at each of ~1.5 M sites, and that alone made the ARM11 code ~3x larger (136 MB
 * -> 47 MB measured with measure_arm_size.py). A call per access is also kinder to the ARM11's small I-cache.
 * Define WII_MEM_INLINE (for every file of a build, wii_mem.c included) to get the inline versions back.
 */
#ifdef WII_MEM_INLINE
#define wii_load_u8   wii_load_u8_inline
#define wii_load_u16  wii_load_u16_inline
#define wii_load_u32  wii_load_u32_inline
#define wii_load_u64  wii_load_u64_inline
#define wii_store_u8  wii_store_u8_inline
#define wii_store_u16 wii_store_u16_inline
#define wii_store_u32 wii_store_u32_inline
#define wii_store_u64 wii_store_u64_inline
#else
uint8_t  wii_load_u8 (uint32_t a);
uint16_t wii_load_u16(uint32_t a);
uint32_t wii_load_u32(uint32_t a);
uint64_t wii_load_u64(uint32_t a);
void     wii_store_u8 (uint32_t a, uint8_t v);
void     wii_store_u16(uint32_t a, uint16_t v);
void     wii_store_u32(uint32_t a, uint32_t v);
void     wii_store_u64(uint32_t a, uint64_t v);
#endif

/*
 * Hot forms (2026-12-13), used only in the guest functions listed in hot_functions.txt (tools/hot_inline.py rewrites
 * their PPC_*_INL / wii_*_hot calls). MEM1 (83.7% of all guest accesses over boot + title + map + 1-1, host count with
 * WII_COUNT_REGIONS) is handled inline with the same test wii_translate makes first; MEM2, locked cache and MMIO call
 * the out-of-line helper above, so the results are identical. Inlining the whole wii_translate instead made the hot
 * functions up to 7.6x larger on ARM (sub_802821E0: 16.8 -> 128.8 KB), too much for the 3DS.
 */
#if defined(__GNUC__)
#  define WII_HOT static inline __attribute__((always_inline))
#  define WII_LIKELY(c) __builtin_expect(!!(c), 1)
#else
#  define WII_HOT static inline
#  define WII_LIKELY(c) (c)
#endif
#define WII_IN_MEM1(a, size) WII_LIKELY(((a) & WII_PHYS_MASK) <= WII_MEM1_MAP_SIZE - (size))
WII_HOT uint8_t  wii_load_u8_hot (uint32_t a) { if (WII_IN_MEM1(a, 1)) { WII_COUNT_REGION(0); return wii_mem1[a & WII_PHYS_MASK]; } return wii_load_u8(a); }
WII_HOT uint16_t wii_load_u16_hot(uint32_t a) { if (WII_IN_MEM1(a, 2)) { uint16_t v; WII_COUNT_REGION(0); memcpy(&v, wii_mem1 + (a & WII_PHYS_MASK), 2); return WII_BSWAP16(v); } return wii_load_u16(a); }
WII_HOT uint32_t wii_load_u32_hot(uint32_t a) { if (WII_IN_MEM1(a, 4)) { uint32_t v; WII_COUNT_REGION(0); memcpy(&v, wii_mem1 + (a & WII_PHYS_MASK), 4); return WII_BSWAP32(v); } return wii_load_u32(a); }
WII_HOT uint64_t wii_load_u64_hot(uint32_t a) { if (WII_IN_MEM1(a, 8)) { uint64_t v; WII_COUNT_REGION(0); memcpy(&v, wii_mem1 + (a & WII_PHYS_MASK), 8); return WII_BSWAP64(v); } return wii_load_u64(a); }
WII_HOT void wii_store_u8_hot (uint32_t a, uint8_t v)  { if (WII_IN_MEM1(a, 1)) { WII_COUNT_REGION(0); wii_mem1[a & WII_PHYS_MASK] = v; return; } wii_store_u8(a, v); }
WII_HOT void wii_store_u16_hot(uint32_t a, uint16_t v) { if (WII_IN_MEM1(a, 2)) { WII_COUNT_REGION(0); v = WII_BSWAP16(v); memcpy(wii_mem1 + (a & WII_PHYS_MASK), &v, 2); return; } wii_store_u16(a, v); }
WII_HOT void wii_store_u32_hot(uint32_t a, uint32_t v) { if (WII_IN_MEM1(a, 4)) { WII_COUNT_REGION(0); v = WII_BSWAP32(v); memcpy(wii_mem1 + (a & WII_PHYS_MASK), &v, 4); return; } wii_store_u32(a, v); }
WII_HOT void wii_store_u64_hot(uint32_t a, uint64_t v) { if (WII_IN_MEM1(a, 8)) { WII_COUNT_REGION(0); v = WII_BSWAP64(v); memcpy(wii_mem1 + (a & WII_PHYS_MASK), &v, 8); return; } wii_store_u64(a, v); }

/*
 * Drop-in replacements for XenonRecomp's PPC_LOAD_* / PPC_STORE_* macros (ppc_context.h guards
 * them with #ifndef, so define these in ppc_config.h BEFORE including ppc_context.h).
 * They ignore the `base` argument of the recompiled functions.
 */
#define PPC_LOAD_U8(x)      wii_load_u8((uint32_t)(x))
#define PPC_LOAD_U16(x)     wii_load_u16((uint32_t)(x))
#define PPC_LOAD_U32(x)     wii_load_u32((uint32_t)(x))
#define PPC_LOAD_U64(x)     wii_load_u64((uint32_t)(x))
#define PPC_STORE_U8(x, y)  wii_store_u8((uint32_t)(x), (y))
#define PPC_STORE_U16(x, y) wii_store_u16((uint32_t)(x), (y))
#define PPC_STORE_U32(x, y) wii_store_u32((uint32_t)(x), (y))
#define PPC_STORE_U64(x, y) wii_store_u64((uint32_t)(x), (y))
#define PPC_LOAD_U8_INL(x)      wii_load_u8_hot((uint32_t)(x))       /* hot functions only, see wii_*_hot */
#define PPC_LOAD_U16_INL(x)     wii_load_u16_hot((uint32_t)(x))
#define PPC_LOAD_U32_INL(x)     wii_load_u32_hot((uint32_t)(x))
#define PPC_LOAD_U64_INL(x)     wii_load_u64_hot((uint32_t)(x))
#define PPC_STORE_U8_INL(x, y)  wii_store_u8_hot((uint32_t)(x), (y))
#define PPC_STORE_U16_INL(x, y) wii_store_u16_hot((uint32_t)(x), (y))
#define PPC_STORE_U32_INL(x, y) wii_store_u32_hot((uint32_t)(x), (y))
#define PPC_STORE_U64_INL(x, y) wii_store_u64_hot((uint32_t)(x), (y))

#ifdef __cplusplus
}
#endif
#endif /* WII_MEM_H */
