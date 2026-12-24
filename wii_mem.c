#include "wii_mem.h"
#include "wii_wgpipe.h"

uint8_t*          wii_mem1;
uint8_t*          wii_mem2;
static uint8_t    wii_lc_default[WII_LC_SIZE];
uint8_t*          wii_lc = wii_lc_default;
wii_mmio_load_fn  wii_mmio_load_hook;
wii_mmio_store_fn wii_mmio_store_hook;
wii_mmio_store_fn wii_wgpipe_store_hook;
wii_fault_fn      wii_fault_hook;

void wii_mem_init(uint8_t* mem1, uint8_t* mem2)
{
    wii_mem1 = mem1;
    wii_mem2 = mem2;
}

static int wii_is_mmio(uint32_t addr, unsigned size)
{
    uint32_t p = addr & WII_PHYS_MASK;
    return p >= WII_MMIO_PHYS && (p - WII_MMIO_PHYS) <= WII_MMIO_SIZE - size;
}

#ifdef WII_COUNT_REGIONS
unsigned long long wii_region_hits[4];
#endif

uint64_t wii_load_slow(uint32_t addr, unsigned size)
{
    if (wii_is_mmio(addr, size))
        return wii_mmio_load_hook ? wii_mmio_load_hook(addr, size) : 0;
    if (wii_fault_hook) wii_fault_hook(addr, size, 0);
    return 0;
}

uint8_t  wii_wg_pipe[32];
unsigned wii_wg_n;
int      wii_wg_fast;
void   (*wii_wg_full)(void);
WiiWgRoom wii_wg_room;
int    (*wii_wg_direct)(unsigned size, uint64_t value);
unsigned long long wii_wg_fast_stores, wii_wg_fast_bytes;

void wii_store_slow(uint32_t addr, unsigned size, uint64_t value)
{
    if ((addr & ~31u) == WII_WGPIPE_LINE) {
        if (wii_wg_fast && wii_wg_direct && (size == 4 || size == 1 || size == 2 || size == 8) && wii_wg_direct(size, value)) return;
        if (wii_wg_fast && wii_wg_n + size <= 32u && (size == 4 || size == 1 || size == 2 || size == 8)) {   /* wii_wgpipe.h */
            uint8_t* p = wii_wg_pipe + wii_wg_n;
            switch (size) {
            case 4: { const uint32_t v = WII_BSWAP32((uint32_t)value); memcpy(p, &v, 4); break; }
            case 1: p[0] = (uint8_t)value; break;
            case 2: { const uint16_t v = WII_BSWAP16((uint16_t)value); memcpy(p, &v, 2); break; }
            default: { const uint64_t v = WII_BSWAP64(value); memcpy(p, &v, 8); break; }
            }
            wii_wg_n += size;
            wii_wg_fast_stores++;
            wii_wg_fast_bytes += size;
            if (wii_wg_n == 32u) wii_wg_full();
            return;
        }
        if (wii_wgpipe_store_hook) { wii_wgpipe_store_hook(addr, size, value); return; }
    }
    if (wii_is_mmio(addr, size)) {
        if (wii_mmio_store_hook) wii_mmio_store_hook(addr, size, value);
        return;
    }
    if (wii_fault_hook) wii_fault_hook(addr, size, 1);
}

/* Pipe stores whose address is known at translation time (wii_fast.h): the same gather buffer, no address tests.
 * Not counted in wii_wg_fast_stores. */
#define WII_WG_ST(bits, bytes, conv) \
void wii_wg_st##bits(uint32_t value) \
{ \
    uint8_t* const p = wii_wg_p; \
    if (__builtin_expect((uintptr_t)wii_wg_lim - (uintptr_t)p >= bytes, 1)) { \
        const uint##bits##_t v = (uint##bits##_t)conv((uint##bits##_t)value); \
        memcpy(p, &v, bytes); \
        wii_wg_p = p + bytes; \
        return; \
    } \
    wii_store_slow(WII_WGPIPE_LINE, bytes, (uint##bits##_t)value); \
}
void wii_wg_st8(uint32_t value); void wii_wg_st16(uint32_t value); void wii_wg_st32(uint32_t value);
WII_WG_ST(8, 1, ) WII_WG_ST(16, 2, WII_BSWAP16) WII_WG_ST(32, 4, WII_BSWAP32)

/* the slow end of a group of pipe stores (wii_fast.h wii_wgb_end): the room was too small, the bytes are in p */
void wii_wg_put(const uint8_t* p, unsigned n);
void wii_wg_put(const uint8_t* p, unsigned n)
{
    for (; n >= 4; n -= 4, p += 4) wii_wg_st32((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]);
    for (; n; n--) wii_wg_st8(*p++);
}

#ifndef WII_MEM_INLINE
/* Out-of-line guest loads/stores (see wii_mem.h): the bodies are the inline versions. */
uint8_t  wii_load_u8 (uint32_t a) { return wii_load_u8_inline(a); }
uint16_t wii_load_u16(uint32_t a) { return wii_load_u16_inline(a); }
uint32_t wii_load_u32(uint32_t a) { return wii_load_u32_inline(a); }
uint64_t wii_load_u64(uint32_t a) { return wii_load_u64_inline(a); }
void     wii_store_u8 (uint32_t a, uint8_t v)  { wii_store_u8_inline(a, v); }
void     wii_store_u16(uint32_t a, uint16_t v) { wii_store_u16_inline(a, v); }
void     wii_store_u32(uint32_t a, uint32_t v) { wii_store_u32_inline(a, v); }
void     wii_store_u64(uint32_t a, uint64_t v) { wii_store_u64_inline(a, v); }
#endif
