/* test_wii_fast.c - guest RAM at a fixed host address (WII_FLAT_RAM, wii_mem.h) and the accesses without a range test
 * (wii_fast.h, used by ppc_opt/): every form must read and write the same bytes as the range-checked wii_load_* / wii_store_*,
 * at every alignment, in MEM1, module RAM, MEM2 and the moved locked cache, also through the uncached mirror and the old
 * locked-cache address; just outside of RAM the host faults (so no access can hit other memory unseen).
 * gcc -std=gnu11 -O2 -DWII_FLAT_RAM -I. wii_mem.c test_wii_fast.c */
#include "wii_fast.h"
#include <stdio.h>
#include <string.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
static unsigned long checks; static int fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (fails++ < 20) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static uint64_t rs = 88172645463325252ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static sigjmp_buf jb; static void segv(int s) { (void)s; siglongjmp(jb, 1); }
static int faults(uint32_t a) { volatile uint32_t v; if (sigsetjmp(jb, 1)) return 1; v = wii_r_ld32(a); (void)v; return 0; }
/* the pipe's room, 32..96 bytes at a time, as wii_gxfifo.c direct_store */
static uint8_t *pipe_out, *pipe_ring; static unsigned pipe_n, pipe_rooms;
static int pipe_room(unsigned size, uint64_t value)
{
    for (unsigned i = 0; i < size; i++) {
        if (wii_wg_p == wii_wg_lim) {
            memcpy(pipe_out + pipe_n, pipe_ring, (size_t)(wii_wg_p - pipe_ring)); pipe_n += (unsigned)(wii_wg_p - pipe_ring);
            wii_wg_p = pipe_ring; wii_wg_lim = pipe_ring + 32 * (1 + pipe_rooms++ % 3);
        }
        *wii_wg_p++ = (uint8_t)(value >> (8 * (size - 1 - i)));
    }
    return 1;
}
int main(void)
{
    /* as the launcher: 4 GB of nothing, guest RAM in it */
    if (mmap((void*)(uintptr_t)WII_HOST_BIAS, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED) { printf("SKIP: no 4 GB of address space here\n"); return 0; }
    uint8_t* ram = WII_FLAT_PTR(0x80000000u);
    if (mprotect(ram, WII_RAM_SIZE, PROT_READ | PROT_WRITE)) { perror("mprotect"); return 1; }
    wii_mem1 = ram; wii_mem2 = ram + WII_MEM2_PHYS; wii_lc = ram + WII_MEM2_PHYS + WII_MEM2_SIZE;
    CHECK(WII_MEM2_BASE == 0x81E00000u && WII_LC_ALIAS == 0x85200000u && WII_RAM_SIZE == 0x05200000u + WII_LC_SIZE, "layout: MEM2 %08X, locked cache %08X, %X bytes", WII_MEM2_BASE, WII_LC_ALIAS, WII_RAM_SIZE);
    static const uint32_t seg[6] = {0x80000000u, 0x81800000u - 64, 0x81E00000u - 64, 0x81E00000u, 0x85200000u - 64, 0x85200000u};
    for (int n = 0; n < 400000; n++) {
        const uint32_t a = n & 1 ? seg[rnd() % 6] + (uint32_t)(rnd() % 120) : 0x80000000u + (uint32_t)(rnd() % (WII_RAM_SIZE - 8));
        const uint64_t v = rnd();
        uint8_t* h = wii_translate(a, 8);
        CHECK(h == WII_FLAT_PTR(a), "%08X -> %p", a, (void*)h);
        switch (n >> 1 & 3) {
        case 0: wii_f_st8(a, (uint8_t)v); CHECK(wii_load_u8(a) == (uint8_t)v, "st8 %08X", a); wii_store_u8(a, (uint8_t)~v); CHECK(wii_f_ld8(a) == (uint8_t)~v, "ld8 %08X", a); break;
        case 1: wii_f_st16(a, (uint16_t)v); CHECK(wii_load_u16(a) == (uint16_t)v && h[0] == (uint8_t)(v >> 8), "st16 %08X", a); wii_store_u16(a, (uint16_t)~v); CHECK(wii_f_ld16(a) == (uint16_t)~v, "ld16 %08X", a); break;
        case 2: wii_f_st32(a, (uint32_t)v); CHECK(wii_load_u32(a) == (uint32_t)v && h[0] == (uint8_t)(v >> 24), "st32 %08X", a); wii_store_u32(a, (uint32_t)~v); CHECK(wii_f_ld32(a) == (uint32_t)~v, "ld32 %08X", a); break;
        default: wii_f_st64(a, v); CHECK(wii_load_u64(a) == v && h[0] == (uint8_t)(v >> 56), "st64 %08X", a); wii_store_u64(a, ~v); CHECK(wii_f_ld64(a) == ~v, "ld64 %08X", a); break;
        }
    }
    /* psq_l of 8 / 16 bit numbers: the short forms = wii_psq_load, all types (float and the reserved ones too), all scales */
    for (int n = 0; n < 400000; n++) {
        const uint32_t a = 0x80000000u + (uint32_t)(rnd() % (WII_RAM_SIZE - 8)), gqr = (uint32_t)(n & 7) << 16 | (n & 8 ? 0 : (uint32_t)(rnd() & 63) << 24) | (uint32_t)(rnd() & 0x3F07);
        WiiPS w1, w2; const uint32_t v[2] = {(uint32_t)rnd(), (uint32_t)rnd()};
        if ((n & 7) < 4) { wii_store_u32(a, wii_f32_bits((float)(int32_t)v[0])); wii_store_u32(a + 4, wii_f32_bits((float)(int32_t)v[1])); }
        else { wii_store_u32(a, n & 16 ? v[0] : (uint32_t[]){0, 0x80008000u, 0xFFFFFFFFu, 0x7FFF7FFFu}[n >> 5 & 3]); }
        wii_psq_load(&w1, a, 1, gqr); wii_psq_load(&w2, a, 0, gqr);
        const double g1 = wii_f_psq_l1(a, gqr); const WiiPS g2 = wii_f_psq_l2(a, gqr);
        CHECK(!memcmp(&g1, &w1.ps0, 8) && w1.ps1 == 1.0, "psq_l1 type %d gqr %08X: %g, right %g", n & 7, gqr, g1, w1.ps0);
        CHECK(!memcmp(&g2, &w2, 16), "psq_l2 type %d gqr %08X: %g %g, right %g %g", n & 7, gqr, g2.ps0, g2.ps1, w2.ps0, w2.ps1);
    }
    /* the SDK's casts through GQR2..5: load and store = wii_psq_load / wii_psq_store_one, with the SDK's GQR values and with any other */
    { unsigned n = 0; const unsigned bad = wii_fast_conv_check(&n); CHECK(!bad && n == 4096, "conversions: %u of %u differ", bad, n); }
    for (int n = 0; n < 800000; n++) {
        const uint32_t type = 4 + (n & 3), a = 0x80000000u + (uint32_t)(rnd() % (WII_RAM_SIZE - 8)), gqr = n & 4 ? type << 16 | type : (uint32_t)rnd() & 0x3F073F07;
        const uint32_t o = (uint32_t)rnd(), bits = n & 8 ? (uint32_t)rnd() : ((uint32_t)rnd() & 0x807FFFFFu) | (uint32_t)(120 + rnd() % 14) << 23;
        const double v = n & 16 ? (double)wii_bits_f32(bits) : (double)wii_bits_f32(bits) * (1.0 + 1e-9); WiiPS w; double g;
        wii_store_u32(a, o); wii_psq_load(&w, a, 1, gqr);
        g = type == 4 ? wii_f_psq_l1_u8(a, gqr) : type == 5 ? wii_f_psq_l1_u16(a, gqr) : type == 6 ? wii_f_psq_l1_s8(a, gqr) : wii_f_psq_l1_s16(a, gqr);
        CHECK(!memcmp(&g, &w.ps0, 8), "cast load type %u gqr %08X: %g, right %g", type, gqr, g, w.ps0);
        wii_psq_store_one(v, a, WII_GQR_ST_TYPE(gqr), WII_GQR_ST_SCALE(gqr)); const uint32_t right = wii_load_u32(a); wii_store_u32(a, o);
        if (type == 4) wii_f_psq_s1_u8(v, a, gqr); else if (type == 5) wii_f_psq_s1_u16(v, a, gqr); else if (type == 6) wii_f_psq_s1_s8(v, a, gqr); else wii_f_psq_s1_s16(v, a, gqr);
        CHECK(wii_load_u32(a) == right, "cast store type %u gqr %08X of %g: %08X, right %08X", type, gqr, v, wii_load_u32(a), right);
    }
    /* groups of pipe stores = the single stores, whatever room is left (direct mode as wii_gxfifo.c does it) */
    static uint8_t ring[4096], want[4096], got[4096];
    for (int m = 0; m < 2; m++) {
        uint8_t* const o = m ? got : want; unsigned k = 0; rs = 4242; pipe_out = o; pipe_n = 0; pipe_ring = ring; wii_wg_direct = pipe_room; wii_wg_fast = 1;
        wii_wg_p = ring; wii_wg_lim = ring;
        while (k < 3800) {
            const uint32_t x = (uint32_t)rnd(), y = (uint32_t)rnd(), z = (uint32_t)rnd();
            if (!m) { wii_wg_st8(x); wii_wg_st32(y); wii_wg_st16(z); wii_wg_st32(x ^ z); }
            else { uint8_t t_g[11]; uint8_t* const g_ = wii_wgb_begin(11, t_g); wii_wgb_st8(g_ + 0, x); wii_wgb_st32(g_ + 1, y); wii_wgb_st16(g_ + 5, z); wii_wgb_st32(g_ + 7, x ^ z); wii_wgb_end(g_, 11, t_g); }
            k += 11;
        }
        memcpy(pipe_out + pipe_n, pipe_ring, (size_t)(wii_wg_p - ring)); pipe_n += (unsigned)(wii_wg_p - ring);
        CHECK(pipe_n == k, "pipe: %u bytes of %u", pipe_n, k);
    }
    CHECK(pipe_rooms > 100, "pipe: only %u rooms", pipe_rooms); CHECK(!memcmp(want, got, pipe_n), "pipe groups give other bytes");
    wii_wg_direct = NULL; wii_wg_p = wii_wg_lim = NULL; wii_wg_fast = 0;
    CHECK(wii_translate(0xC0001234u, 4) == ram + 0x1234, "uncached mirror");
    CHECK(wii_translate(0xE0000010u, 4) == wii_lc + 16, "locked cache at its old address");
    CHECK(!wii_translate(0x80000000u + WII_RAM_SIZE - 2, 4) && !wii_translate(0xCC008000u, 4), "no pointer outside");
    signal(SIGSEGV, segv); signal(SIGBUS, segv);
    static const uint32_t out[6] = {0x7FFFFFF0u, 0, 0x80000000u + ((WII_RAM_SIZE + 4095) & ~4095u), 0x90000000u, 0xCC008000u, 0xFFFFFFF0u};
    for (int i = 0; i < 6; i++) CHECK(faults(out[i]), "%08X did not fault", out[i]);
    CHECK(!faults(0x80000000u) && !faults(0x80000000u + WII_RAM_SIZE - 4), "the ends of RAM fault");
    /* floats: exact for every single; back again the same bits */
    for (int n = 0; n < 400000; n++) {
        const uint32_t b = (uint32_t)rnd(); if ((b & 0x7F800000) == 0x7F800000 && (b & 0x7FFFFF)) continue;
        const double d = wii_f_s2d(b);
        CHECK(d == (double)wii_bits_f32(b) && wii_f_d2s(d) == b, "float %08X", b);
    }
    printf("flat guest RAM, accesses without range test: %lu checks, %d failures\n", checks, fails);
    return fails != 0;
}
