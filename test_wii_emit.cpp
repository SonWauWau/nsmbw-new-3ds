// End-to-end: programs emitted by wii_emit, run against the Python reference state.
#include "wii_mem.h"
#include "wii_ps.h"
#include "wii_hle.h"
static uint64_t fixed_tb(void) { return 0x123456789ABCDEF0ull; }
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

struct Reg { uint32_t u32; };
struct CRF { uint8_t lt, gt, eq, so; };
struct XER { uint8_t so, ov, ca; };
#define R8(p) Reg p##0, p##1, p##2, p##3, p##4, p##5, p##6, p##7
#define F8(p) WiiPS p##0, p##1, p##2, p##3, p##4, p##5, p##6, p##7
struct Ctx
{
    Reg r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, r13, r14, r15,
        r16, r17, r18, r19, r20, r21, r22, r23, r24, r25, r26, r27, r28, r29, r30, r31;
    WiiPS f0, f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12, f13, f14, f15,
          f16, f17, f18, f19, f20, f21, f22, f23, f24, f25, f26, f27, f28, f29, f30, f31;
    CRF cr0, cr1, cr2, cr3, cr4, cr5, cr6, cr7;
    uint32_t gqr[8];
    XER xer;
};
static Reg*   R(Ctx& c, int i) { return &c.r0 + i; }   // members are contiguous, same type
static WiiPS* F(Ctx& c, int i) { return &c.f0 + i; }
static CRF*   C(Ctx& c, int i) { return &c.cr0 + i; }
static_assert(sizeof(Reg) == 4 && offsetof(Ctx, r31) == 31 * 4, "layout");

#include "progs_gen.inc"

static uint64_t fnv(const uint8_t* p, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}
static uint32_t sbits(double d) { return wii_f32_bits((float)d); }

int main()
{
    const uint32_t RB = 0x80100000u, RSIZE = 0x4000;
    std::vector<uint8_t> pb, mb;
    { FILE* f = fopen("progs.bin", "rb"); fseek(f, 0, SEEK_END); pb.resize(ftell(f)); fseek(f, 0, SEEK_SET); if (fread(pb.data(), 1, pb.size(), f) != pb.size()) return 2; fclose(f); }
    { FILE* f = fopen("mem.bin", "rb"); fseek(f, 0, SEEK_END); mb.resize(ftell(f)); fseek(f, 0, SEEK_SET); if (fread(mb.data(), 1, mb.size(), f) != mb.size()) return 2; fclose(f); }
    uint8_t* m1 = (uint8_t*)calloc(1, WII_MEM1_MAP_SIZE);
    uint8_t* m2 = (uint8_t*)calloc(1, WII_MEM2_SIZE);
    wii_mem_init(m1, m2);
    wii_timebase_hook = fixed_tb;
    int bad_progs = 0;
    long checks = 0, fails = 0;
    for (int p = 0; p < prog_count; p++)
    {
        const uint32_t* w = (const uint32_t*)(pb.data() + (size_t)p * 236 * 4);
        Ctx ctx; memset(&ctx, 0, sizeof(ctx));
        wii_msr = 0; memset(wii_spr, 0, sizeof(wii_spr)); memset(wii_sr, 0, sizeof(wii_sr));
        ctx.xer.ca = (uint8_t)w[218];
        for (int i = 0; i < 32; i++) { F(ctx, i)->ps0 = (double)wii_bits_f32(w[i]); F(ctx, i)->ps1 = (double)wii_bits_f32(w[32 + i]); }
        for (int i = 0; i < 32; i++) R(ctx, i)->u32 = w[64 + i];
        for (int i = 0; i < 8; i++)  ctx.gqr[i] = w[96 + i];
        memcpy(m1 + (RB & WII_PHYS_MASK), mb.data() + (size_t)p * RSIZE, RSIZE);

        progs[p](ctx);

        const uint32_t* x = w + 104;
        int bad = 0;
        for (int i = 0; i < 32; i++)
        {
            const WiiPS* f = F(ctx, i);
            checks += 2;
            if (sbits(f->ps0) != x[i] || (double)(float)f->ps0 != f->ps0) { bad++; if (fails + bad < 10) printf("prog %d f%d.ps0 got %08X want %08X\n", p, i, sbits(f->ps0), x[i]); }
            if (sbits(f->ps1) != x[32 + i] || (double)(float)f->ps1 != f->ps1) { bad++; if (fails + bad < 10) printf("prog %d f%d.ps1 got %08X want %08X\n", p, i, sbits(f->ps1), x[32 + i]); }
        }
        for (int i = 0; i < 32; i++) { checks++; if (R(ctx, i)->u32 != x[64 + i]) { bad++; if (fails + bad < 10) printf("prog %d r%d got %08X want %08X\n", p, i, R(ctx, i)->u32, x[64 + i]); } }
        for (int i = 0; i < 8; i++)
        {
            const auto* c = C(ctx, i);
            uint32_t v = (c->lt << 3) | (c->gt << 2) | (c->eq << 1) | c->so;
            checks++; if (v != x[96 + i]) { bad++; if (fails + bad < 10) printf("prog %d cr%d got %X want %X\n", p, i, v, x[96 + i]); }
        }
        for (int i = 0; i < 8; i++) { checks++; if (ctx.gqr[i] != x[104 + i]) bad++; }
        uint64_t h = fnv(m1 + (RB & WII_PHYS_MASK), RSIZE);
        checks++; if ((uint32_t)h != x[112] || (uint32_t)(h >> 32) != x[113]) { bad++; if (fails + bad < 10) printf("prog %d memory hash mismatch\n", p); }
        checks++; if (ctx.xer.ca != w[219]) { bad++; if (fails + bad < 10) printf("prog %d xer.ca got %u want %u\n", p, ctx.xer.ca, w[219]); }
        for (int i = 0; i < 16; i++) { checks++; if (wii_sr[i] != w[220 + i]) { bad++; if (fails + bad < 10) printf("prog %d sr%d got %08X want %08X\n", p, i, wii_sr[i], w[220 + i]); } }
        if (bad) bad_progs++;
        fails += bad;
    }
    printf("emit end-to-end: %d programs, %ld checks, %ld failed, %d bad programs\n", prog_count, checks, fails, bad_progs);
    return fails ? 1 : 0;
}
