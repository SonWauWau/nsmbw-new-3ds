/* wii_collide.h (the native loop over every pair) against the game's own recompiled 8008C9E0: random lists of actors whose callbacks move,
 * change, unlink and add actors; afterwards all of guest memory, the calls and their order must be the same. Needs ppc/ (from his main.dol). */
#include "ppc_recomp_shared.h"
#include "wii_mem.h"
#include "wii_collide.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

static std::vector<uint8_t> m1(WII_MEM1_MAP_SIZE), m2(WII_MEM2_HW_SIZE), start, want;
static int failed;
static unsigned long long calls, tested, passed;
static std::mt19937 rng(20251223);
static uint32_t R(uint32_t n) { return rng() % n; }
enum : uint32_t { STACK = 0x80700000u, SDA = 0x8042F980u, ACT = 0x80500000u, OWN = 0x80520000u, LOG = 0x80540000u, CB = 0x80009000u, N = 40, SZ = 0x100 };

static uint32_t act(uint32_t i) { return ACT + i * SZ; }
static void put_f(uint32_t a, float f) { uint32_t u; std::memcpy(&u, &f, 4); wii_store_u32(a, u); }
static float coord() { switch (R(24)) { case 0: return NAN; case 1: return INFINITY; case 2: return -0.0f; case 3: return 1e-40f; case 4: return 1e30f; default: return (float)((int)R(2000) - 1000) * 0.125f; } }
/* a callback of the game: logged; what it does depends only on the log's length, so both sides do the same */
static PPC_FUNC(callback)
{
    const uint32_t n = wii_load_u32(LOG), a = ctx.r3.u32, b = ctx.r4.u32;
    wii_store_u32(LOG, n + 1);
    if (n < 4000) { wii_store_u32(LOG + 8 + 8 * n, a); wii_store_u32(LOG + 12 + 8 * n, b); }
    uint32_t h = (n * 2654435761u) ^ wii_load_u32(LOG + 4);
    h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
    const uint32_t x = h >> 8 & 1 ? a : b;
    switch (h % 12) {
    case 0: wii_store_u32(x + 48, h); break;
    case 1: wii_store_u8(x + 44, h >> 16 & 7); break;
    case 2: wii_store_u8(x + 161, h >> 16 & 3); break;
    case 3: put_f(wii_load_u32(x + 4) + 172, (float)(h >> 24)); break;
    case 4: put_f(x + 36, (float)(h >> 26)); break;
    case 5: wii_store_u32(x + 16, act(h >> 12 & 31) > x ? act(h >> 12 & 31) : 0); break;      /* the list changes (never backwards: it must end) */
    case 6: wii_store_u8(x + 159, h >> 20 & 7); break;
    case 7: wii_store_u32(x + 8, wii_load_u32((h >> 9 & 1 ? a : b) + 4)); break;
    case 8: wii_store_u8(x + 158, h >> 20 & 3); break;
    default: break;
    }
    ctx.r3.u64 = h; ctx.r4.u64 = ctx.r5.u64 = 0xDEADBEEF; ctx.f1.f64 = 1e9;
}
extern "C" { PPC_FUNC(__imp__sub_8008C9E0); PPC_FUNC(__imp__sub_8008C6E0); PPC_FUNC(__imp__sub_8008CBA0); PPC_FUNC(__imp__sub_8008CF80); PPC_FUNC(__imp__sub_8008D460);
             PPC_FUNC(__imp__sub_8008D8B0); PPC_FUNC(__imp__sub_8008CDA0); PPC_FUNC(__imp__sub_8008D450); PPC_FUNC(__imp__sub_8008D8A0); }
static PPCFunc* find(uint32_t a)
{
    switch (a) {
    case 0x8008CBA0u: return __imp__sub_8008CBA0; case 0x8008CF80u: return __imp__sub_8008CF80; case 0x8008D460u: return __imp__sub_8008D460;
    case 0x8008D8B0u: return __imp__sub_8008D8B0; case 0x8008CDA0u: return __imp__sub_8008CDA0; case 0x8008D450u: return __imp__sub_8008D450;
    case 0x8008D8A0u: return __imp__sub_8008D8A0; case CB: return callback;
    }
    std::printf("FAIL unknown function %08X\n", a); std::exit(1);
}

extern "C" void* wii_func_lookup(uint32_t a) { return (void*)find(a); }

static void fill(int n)
{
    for (uint32_t i = 0; i < 0x40000; i += 4) wii_store_u32(ACT + i, 0);
    const uint32_t count = R(8) == 0 ? R(3) : 2 + R(N - 2), easy = R(3), cats = 1 + R(easy ? 4 : 33);
    for (uint32_t i = 0; i < N; i++) {
        const uint32_t a = act(i), own = OWN + 0x100 * (R(6) == 0 ? R(N) : i);
        for (uint32_t o = 0; o < 0xA4; o += 4) wii_store_u32(a + o, (uint32_t)rng());
        wii_store_u32(a + 4, own); wii_store_u32(a + 8, R(5) == 0 ? OWN + 0x100 * R(N) : 0);
        wii_store_u32(a + 16, i + 1 < count ? act(i + 1) : 0);
        for (uint32_t o = 28; o < 44; o += 4) put_f(a + o, coord());
        wii_store_u8(a + 44, (uint8_t)(easy ? R(cats) : R(256))); wii_store_u8(a + 45, (uint8_t)(easy ? R(4) : R(256)));
        if (easy) { wii_store_u32(a + 48, R(3) ? ~0u : R(16)); wii_store_u32(a + 52, R(3) ? ~0u : R(16)); }
        wii_store_u16(a + 56, (uint16_t)R(8)); wii_store_u32(a + 60, R(5) ? CB : 0);
        wii_store_u8(a + 158, (uint8_t)(R(3) ? 0 : R(4))); wii_store_u8(a + 159, (uint8_t)(1 + R(3))); wii_store_u8(a + 160, (uint8_t)(R(8) == 0));
        wii_store_u8(a + 161, (uint8_t)(R(8) == 0 ? R(4) : R(2)));
        put_f(OWN + 0x100 * i + 172, coord()); put_f(OWN + 0x100 * i + 176, coord());
    }
    wii_store_u32(SDA - 22560, count ? ACT : 0);
    wii_store_u32(LOG, 0); wii_store_u32(LOG + 4, (uint32_t)n * 7919u);
}
static PPCContext& fresh()
{
    alignas(64) static PPCContext ctx;
    std::memset((void*)&ctx, 0, sizeof ctx);
    ctx.r1.u64 = STACK; ctx.r13.u64 = SDA; ctx.r2.u64 = 0x80433360u;
    return ctx;
}
int main(int argc, char** argv)
{
    wii_mem1 = m1.data(); wii_mem2 = m2.data();
    FILE* f = argc > 1 ? std::fopen(argv[1], "rb") : nullptr;                 /* the table of shape tests and the constants */
    if (!f) { std::printf("FAIL no main.dol\n"); return 1; }
    std::vector<uint8_t> d(0x400000);
    const size_t got = std::fread(d.data(), 1, d.size(), f); std::fclose(f);
    auto be = [&](size_t o) { return (uint32_t)d[o] << 24 | d[o + 1] << 16 | d[o + 2] << 8 | d[o + 3]; };
    for (int s = 0; s < 18 && got; s++) if (const uint32_t size = be(144 + 4 * s)) std::memcpy(&m1[be(72 + 4 * s) & 0x3FFFFFFu], &d[be(4 * s)], size);
    if (wii_load_u32(WII_COLLIDE_TABLE) != WII_COLLIDE_RECTS) { std::printf("FAIL main.dol not loaded\n"); return 1; }
    uint8_t* const base = m1.data();
    const int runs = argc > 2 ? std::atoi(argv[2]) : 3000;
    std::vector<uint8_t> first(m1.begin() + 0x500000, m1.begin() + 0x560000);
    for (int n = 0; n < runs && failed < 8; n++) {
        fill(n);
        std::memset(&m1[STACK - 0x80000000u - 0x1000], 0, 0x1010);
        start.assign(m1.begin() + 0x500000, m1.begin() + 0x700010);
        __imp__sub_8008C9E0(fresh(), base);
        std::memset(&m1[STACK - 0x80000000u - 0x1000], 0, 0x1010);
        want = m1;
        std::memcpy(&m1[0x500000], start.data(), start.size());
        PPCContext& ctx = fresh();
        wii_collide_all(base, wii_load_u32(SDA - 22560), [&](uint32_t a, uint32_t b) { ctx.r3.u64 = a; ctx.r4.u64 = b; ctx.r5.u64 = 1; passed++; __imp__sub_8008C6E0(ctx, base); });
        std::memset(&m1[STACK - 0x80000000u - 0x1000], 0, 0x1010);
        calls += wii_load_u32(LOG); tested++;
        if (ctx.r1.u32 != STACK) { failed++; std::printf("FAIL #%d r1 %08X\n", n, ctx.r1.u32); }
        if (m1 != want) {
            size_t i = 0; while (m1[i] == want[i]) i++;
            failed++; std::printf("FAIL #%d: differs at 0x%zX (game %02X, ours %02X), callbacks %u / %u\n", n, i, want[i], m1[i], (unsigned)(want[LOG - 0x80000000u + 2] << 8 | want[LOG - 0x80000000u + 3]), wii_load_u32(LOG));
        }
    }
    if (calls < (unsigned)runs) { failed++; std::printf("FAIL only %llu callbacks\n", calls); }
    std::printf("collision of every pair, native vs the game's: %llu lists, %llu pairs passed on, %llu callbacks, %d failed\n", tested, passed, calls, failed);
    return failed != 0;
}
