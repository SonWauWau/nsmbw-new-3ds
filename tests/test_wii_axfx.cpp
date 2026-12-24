/* wii_axfx.c against the game's own (recompiled) functions: random states, then all of guest memory that either side
 * can reach is compared byte by byte (the guest stack below r1 excepted). Needs ppc/ (made from his main.dol). */
#include "ppc_recomp_shared.h"
#include "wii_mem.h"
#include "wii_axfx.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

static void no_syscall(void) {}      /* the cache flush ends in `sc` (wait for the bus): nothing to do */
extern "C" { void (*wii_sc_hook)(void) = no_syscall; }
static std::vector<uint8_t> m1(WII_MEM1_MAP_SIZE), m2(WII_MEM2_HW_SIZE), start1, start2, want1, want2;
static int checks, failed;
static std::mt19937 rng(20251220);
static uint32_t R(uint32_t n) { return n ? rng() % n : 0; }
enum : uint32_t { STACK = 0x80700000u, SDA = 0x8042F980u, ST = 0x80500000u, BUS = 0x80500400u, L1 = 0x90100000u };

static void call(PPCFunc* f, uint32_t r3, uint32_t r4)
{
    alignas(64) static PPCContext ctx;
    std::memset((void*)&ctx, 0, sizeof ctx);
    ctx.r1.u64 = STACK; ctx.r13.u64 = SDA; ctx.r3.u64 = r3; ctx.r4.u64 = r4;
    for (int i = 14; i < 32; i++) (&ctx.r14)[i - 14].u64 = 0x1111u * i;
    f(ctx, m1.data());
    if (ctx.r1.u32 != STACK) { failed++; std::printf("FAIL original left r1 %08X\n", ctx.r1.u32); }
}
static void compare(const char* what, int n)
{
    checks++;
    const uint32_t lo = STACK - 0x80000000u - 0x1000, hi = STACK - 0x80000000u + 0x10;      /* stack frames */
    std::memset(&m1[lo], 0, hi - lo); std::memset(&want1[lo], 0, hi - lo);
    for (int r = 0; r < 2; r++) {
        const std::vector<uint8_t>&a = r ? m2 : m1, &b = r ? want2 : want1;
        if (std::memcmp(a.data(), b.data(), a.size()) == 0) continue;
        size_t i = 0, bad = 0, first = 0;
        for (; i < a.size(); i++) if (a[i] != b[i]) { if (!bad) first = i; bad++; }
        if (failed++ < 12) std::printf("FAIL %s #%d: %zu bytes differ, first at MEM%d+0x%zX (game %02X, ours %02X)\n", what, n, bad, r + 1, first, b[first], a[first]);
        return;
    }
}
static void keep() { start1 = m1; start2 = m2; }
static void swap_to_start() { want1 = m1; want2 = m2; m1 = start1; m2 = start2; }

static uint32_t sample() { switch (R(5)) { case 0: return 0; case 1: return (uint32_t)rng(); default: return (uint32_t)(int32_t)((int)R(400000) - 200000); } }

static void delay_case(int n)
{
    const bool in = R(2), ext = R(2);
    const uint32_t len = R(8) == 0 ? R(96) : 96 + R(3000), pos = R(12) == 0 ? len + R(5) : R(len + 1);
    for (uint32_t i = 0; i < 80; i += 4) wii_store_u32(ST + i, (uint32_t)rng());
    const uint32_t bufs = 0x80510000u, lines = L1 + 4 * R(1000);
    for (uint32_t c = 0; c < 3; c++) {
        wii_store_u32(ST + 4 * c, lines + 0x8000 * c);
        wii_store_u32(BUS + 4 * c, bufs + 0x200 * c); wii_store_u32(BUS + 16 + 4 * c, bufs + 0x800 + 0x200 * c); wii_store_u32(BUS + 32 + 4 * c, bufs + 0x1000 + 0x200 * c);
        for (uint32_t i = 0; i < 3200; i++) wii_store_u32(lines + 0x8000 * c + 4 * i, sample());
        wii_store_u32(ST + 28 + 4 * c, sample());
    }
    for (uint32_t i = 0; i < 0x1600; i += 4) wii_store_u32(bufs + i, sample());
    wii_store_u32(ST + 12, pos); wii_store_u32(ST + 16, len);
    if (R(4)) { wii_store_u32(ST + 24, R(128)); wii_store_u32(ST + 40, R(129)); wii_store_u32(ST + 44, R(129)); wii_store_u32(ST + 48, R(129)); }
    wii_store_u32(ST + 52, R(10) == 0 ? R(4) : 0);
    wii_store_u32(ST + 72, in ? BUS + 16 : 0); wii_store_u32(ST + 76, ext ? BUS + 32 : 0);
    keep(); call(sub_801A5C10, BUS, ST); swap_to_start();
    if (!wii_axfx_delay(BUS, ST)) { failed++; std::printf("FAIL delay #%d refused\n", n); }
    compare("delay", n);
}

static void voices_case(int n)
{
    enum : uint32_t { VOICES = 0x80520000u, PBS = 0x80540000u, ITD = 0x80550000u, HEADS = 0x80378C10u, NV = 24 };
    for (uint32_t i = 0; i < NV * 0x200; i += 4) wii_store_u32(VOICES + i, (uint32_t)rng());
    for (uint32_t i = 0; i < NV * 320; i += 4) wii_store_u32(PBS + i, (uint32_t)rng());
    for (uint32_t i = 0; i < NV * 64; i += 4) wii_store_u32(ITD + i, (uint32_t)rng());
    for (int32_t o = -20880; o < -20560; o += 4) wii_store_u32(SDA + o, (uint32_t)rng());
    for (uint32_t i = 0; i < 32; i++) wii_store_u32(HEADS + 4 * i, 0);
    wii_store_u32(SDA - 20600, PBS); wii_store_u32(SDA - 20588, NV); wii_store_u32(SDA - 20764, 7811 + R(4000));
    wii_store_u32(SDA - 20576, R(3) == 0 ? 20000 + R(60000) : 2000000u);
    for (uint32_t i = 0; i < NV; i++) {
        const uint32_t v = VOICES + i * 0x200, head = HEADS + 4 * (R(3) == 0 ? 0 : 1 + R(31));
        wii_store_u32(v, wii_load_u32(head)); wii_store_u32(head, v);
        wii_store_u32(v + 24, (i * 7) % NV);
        wii_store_u32(v + 36, ITD + 64 * i);
        uint32_t s = 0;
        switch (R(4)) { case 0: break; case 1: s = 1u << R(32); break; default: s = (uint32_t)rng() & (uint32_t)rng() & (R(4) ? 0x7FFFFFFFu : ~0u); }
        wii_store_u32(v + 28, s);
        wii_store_u32(v + 32, R(3) == 0);
        wii_store_u16(v + 56, (uint16_t)(R(4) ? 1 : R(3)));
        wii_store_u16(PBS + ((i * 7) % NV) * 320 + 16, (uint16_t)R(3));
        wii_store_u16(v + 108, (uint16_t)R(3)); wii_store_u16(v + 48, (uint16_t)R(3));
        if (R(2)) wii_store_u16(v + 226, 0);
        if (R(2)) wii_store_u16(v + 234, 0);
        wii_store_u16(v + 254, (uint16_t)R(3)); wii_store_u16(v + 316, (uint16_t)R(4));
        if (R(2)) { wii_store_u16(v + 206, (uint16_t)R(4)); }
    }
    const uint32_t cycles = R(5000);
    keep(); call(sub_801A2B10, cycles, 0); swap_to_start();
    wii_ax_sync_voices(cycles, SDA);
    compare("voices", n);
}

int main(int argc, char** argv)
{
    wii_mem1 = m1.data(); wii_mem2 = m2.data();
    if (argc > 1) {                /* the cost tables come from his main.dol */
        FILE* f = std::fopen(argv[1], "rb");
        std::vector<uint8_t> d(0x400000);
        const size_t got = f ? std::fread(d.data(), 1, d.size(), f) : 0;
        if (f) std::fclose(f);
        auto be = [&](size_t o) { return (uint32_t)d[o] << 24 | d[o + 1] << 16 | d[o + 2] << 8 | d[o + 3]; };
        for (int s = 0; s < 18 && got; s++)
            if (const uint32_t size = be(144 + 4 * s)) std::memcpy(&m1[be(72 + 4 * s) & 0x3FFFFFFu], &d[be(4 * s)], size);
        if (wii_load_u32(0x8032E398u + 4) != 0x198) { std::printf("FAIL main.dol not loaded\n"); return 1; }
    }
    const int runs = argc > 2 ? std::atoi(argv[2]) : 300;
    for (int n = 0; n < runs; n++) delay_case(n);
    for (int n = 0; n < runs; n++) voices_case(n);
    for (uint32_t i = 0; i < 0x600; i += 4) wii_store_u32(0x80510000u + i, 1);      /* reverb off: 3 x 96 words zeroed, nothing else */
    for (uint32_t c = 0; c < 3; c++) wii_store_u32(BUS + 4 * c, 0x80510000u + 0x200 * c);
    wii_store_u32(ST + 268, 0); wii_axfx_reverb_off(BUS, ST);
    for (uint32_t i = 0; i < 0x600; i += 4) { checks++; if (wii_load_u32(0x80510000u + i) != ((i & 0x1FF) < 384 ? 0u : 1u)) failed++; }
    wii_store_u32(ST + 268, 3); wii_store_u32(0x80510000u, 5); wii_axfx_reverb_off(BUS, ST);
    checks++; if (wii_load_u32(ST + 268) != 1 || wii_load_u32(0x80510000u) != 5) { failed++; std::printf("FAIL reverb skip path\n"); }
    std::printf("native AX/AXFX functions vs the game's: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
