#include "wii_mem.h"
#include <stdio.h>
#include <stdlib.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static int faults; static uint32_t last_fault_addr; static int last_fault_store;
static void on_fault(uint32_t a, unsigned s, int st) { (void)s; faults++; last_fault_addr = a; last_fault_store = st; }

static uint32_t mmio_last_addr; static uint64_t mmio_last_val; static unsigned mmio_last_size; static int mmio_stores;
static void on_mmio_store(uint32_t a, unsigned s, uint64_t v) { mmio_last_addr = a; mmio_last_size = s; mmio_last_val = v; mmio_stores++; }
static uint64_t on_mmio_load(uint32_t a, unsigned s) { (void)s; return a ^ 0xABCDu; }

static int wg_stores; static uint32_t wg_last_addr; static unsigned wg_last_size; static uint64_t wg_last_val;
static void on_wgpipe_store(uint32_t a, unsigned size, uint64_t v) { wg_stores++; wg_last_addr = a; wg_last_size = size; wg_last_val = v; }

int main(void)
{
    uint8_t* m1 = (uint8_t*)calloc(1, WII_MEM1_MAP_SIZE);
    uint8_t* m2 = (uint8_t*)calloc(1, WII_MEM2_SIZE);
    wii_mem_init(m1, m2);
    wii_fault_hook = on_fault;
    wii_mmio_store_hook = on_mmio_store;
    wii_mmio_load_hook = on_mmio_load;

    /* big-endian layout in host buffer */
    wii_store_u32(0x80000000, 0x11223344);
    CHECK(m1[0] == 0x11 && m1[1] == 0x22 && m1[2] == 0x33 && m1[3] == 0x44);
    CHECK(wii_load_u32(0x80000000) == 0x11223344);
    CHECK(wii_load_u16(0x80000000) == 0x1122);
    CHECK(wii_load_u16(0x80000002) == 0x3344);
    CHECK(wii_load_u8 (0x80000003) == 0x44);

    /* 64-bit */
    wii_store_u64(0x80001000, 0x0102030405060708ull);
    CHECK(m1[0x1000] == 1 && m1[0x1007] == 8);
    CHECK(wii_load_u64(0x80001000) == 0x0102030405060708ull);
    CHECK(wii_load_u32(0x80001004) == 0x05060708);

    /* unaligned access (PPC allows it for ints) */
    wii_store_u32(0x80002001, 0xAABBCCDD);
    CHECK(wii_load_u32(0x80002001) == 0xAABBCCDD);
    CHECK(m1[0x2001] == 0xAA);

    /* uncached mirror and physical alias hit the same bytes */
    CHECK(wii_load_u32(0xC0000000) == 0x11223344);
    CHECK(wii_load_u32(0x00000000) == 0x11223344);
    wii_store_u8(0xC0000010, 0x7F);
    CHECK(wii_load_u8(0x80000010) == 0x7F);

    /* MEM2 */
    wii_store_u32(0x90000000, 0xDEADBEEF);
    CHECK(m2[0] == 0xDE && m2[3] == 0xEF);
    CHECK(wii_load_u32(0xD0000000) == 0xDEADBEEF);
    wii_store_u32(0x933FFFFC, 0x12345678);              /* last word the PPC may use (WII_MEM2_SIZE) */
    CHECK(wii_load_u32(0x933FFFFC) == 0x12345678);
    CHECK(m2[WII_MEM2_SIZE - 1] == 0x78);

    /* last word of MEM1 */
    wii_store_u32(0x817FFFFC, 0xCAFEBABE);
    CHECK(wii_load_u32(0x817FFFFC) == 0xCAFEBABE);

    /* module RAM: right after MEM1 in the same buffer, all mirrors; a word may straddle MEM1 -> module RAM */
    faults = 0;
    wii_store_u32(0x81800000, 0x0BADF00D);
    CHECK(m1[WII_MEM1_SIZE] == 0x0B && wii_load_u32(0xC1800000) == 0x0BADF00D && wii_load_u32(0x01800000) == 0x0BADF00D);
    wii_store_u32(0x81DFFFFC, 0x600DCAFE);
    CHECK(m1[WII_MEM1_MAP_SIZE - 1] == 0xFE && wii_load_u32(0x81DFFFFC) == 0x600DCAFE);
    CHECK(wii_load_u32(0x817FFFFE) == 0xBABE0BAD && faults == 0);
    CHECK(WII_MODRAM_BASE == 0x80000000u + WII_MEM1_SIZE);

    /* faults: past module RAM, gap before MEM2, past MEM2, straddling ends */
    CHECK(wii_load_u32(0x81E00000) == 0);
    CHECK(faults == 1 && last_fault_addr == 0x81E00000 && !last_fault_store);
    wii_store_u32(0x94000000, 1);
    CHECK(faults == 2 && last_fault_store);
    wii_load_u8(0x88000000);
    CHECK(faults == 3);
    wii_load_u32(0x81DFFFFE);
    CHECK(faults == 4);
    wii_load_u64(0x933FFFFC);
    CHECK(faults == 5);
    wii_load_u32(0x93400000);                          /* IOS-owned top of MEM2: not backed */
    CHECK(faults == 6 && last_fault_addr == 0x93400000);
    faults = 5;                                        /* the counts below were written before this check */
    CHECK(wii_load_u32(0x817FFFFC) == 0xCAFEBABE);
    CHECK(faults == 5);

    /* MMIO: GX write-gather pipe is 0xCC008000 */
    wii_store_u32(0xCC008000, 0x61000000);
    CHECK(mmio_stores == 1 && mmio_last_addr == 0xCC008000 && mmio_last_size == 4 && mmio_last_val == 0x61000000);
    wii_store_u8(0xCC008000, 0x10);
    CHECK(mmio_stores == 2 && mmio_last_size == 1);
    wii_store_u64(0xCC008000, 0x1122334455667788ull);
    CHECK(mmio_stores == 3 && mmio_last_size == 8 && mmio_last_val == 0x1122334455667788ull);
    CHECK(wii_load_u32(0xCC003000) == (0xCC003000u ^ 0xABCDu));
    CHECK(faults == 5);
    /* Hollywood: IPC mailbox (OSInit talks to IOS through it) is MMIO, not a fault */
    wii_store_u32(0xCD000000, 0x12345678);
    CHECK(mmio_stores == 4 && mmio_last_addr == 0xCD000000 && mmio_last_val == 0x12345678);
    CHECK(wii_load_u32(0xCD800004) == (0xCD800004u ^ 0xABCDu));
    CHECK(wii_load_u32(0x0D000004) == (0x0D000004u ^ 0xABCDu));   /* physical alias */
    CHECK(faults == 5);
    wii_load_u32(0xCE000000);  CHECK(faults == 6);     /* past Hollywood */
    faults = 5;

    /* GX write-gather pipe: its whole 32-byte line goes to its own hook (if set), not the MMIO hook */
    {
        const int before = mmio_stores;
        wii_wgpipe_store_hook = on_wgpipe_store;
        wii_store_u32(0xCC008000, 0x11223344); wii_store_u8(0xCC00801F, 0x55); wii_store_u64(0xCC008008, 0x0102030405060708ull);
        CHECK(wg_stores == 3 && wg_last_addr == 0xCC008008 && wg_last_size == 8 && wg_last_val == 0x0102030405060708ull);
        CHECK(mmio_stores == before);
        wii_store_u32(0xCC008020, 7); wii_store_u32(0xCC007FFC, 7);           /* next / previous line: MMIO hook */
        CHECK(wg_stores == 3 && mmio_stores == before + 2);
        CHECK(wii_load_u32(0xCC008000) == (0xCC008000u ^ 0xABCDu));             /* loads: still the MMIO hook */
        wii_wgpipe_store_hook = 0;
        wii_store_u32(0xCC008000, 9);                                           /* no pipe hook: MMIO hook */
        CHECK(wg_stores == 3 && mmio_stores == before + 3 && mmio_last_addr == 0xCC008000);
    }

    /* hook-less MMIO must not crash */
    wii_mmio_store_hook = 0; wii_mmio_load_hook = 0;
    wii_store_u32(0xCC008000, 1);
    CHECK(wii_load_u32(0xCC008000) == 0);

    /* locked cache at 0xE0000000, 16 KB */
    faults = 0;
    wii_store_u32(0xE0000000, 0x0BADF00D);
    CHECK(wii_lc[0] == 0x0B && wii_load_u32(0xE0000000) == 0x0BADF00D);
    wii_store_u32(0xE0003FFC, 0x11112222);
    CHECK(wii_load_u32(0xE0003FFC) == 0x11112222 && faults == 0);
    wii_load_u32(0xE0004000);  CHECK(faults == 1);     /* past the end */
    wii_load_u32(0xE0003FFE);  CHECK(faults == 2);     /* straddles the end */
    wii_load_u32(0xA0000000);  CHECK(faults == 3);     /* 0xA0 has same phys bits, must not alias LC */
    CHECK(wii_load_u32(0x80000000) == 0x11223344);     /* MEM1 untouched */

    /* the hot forms (PPC_*_INL -> wii_*_hot, tools/hot_inline.py) behave exactly like the plain ones at every
     * region and edge: same values, same MMIO hook calls (count, address, size, value), same bytes in RAM */
    {
        wii_mmio_store_hook = on_mmio_store; wii_mmio_load_hook = on_mmio_load;
        const uint32_t end1 = 0x80000000u + WII_MEM1_MAP_SIZE;
        const uint32_t addrs[] = { 0x80001234u, 0xC0001234u, 0x00001234u, 0x40001234u, end1 - 8, end1 - 4, end1 - 2,
                                   end1 - 1, end1, 0x90123456u, 0xD0123456u, 0xE0000100u, 0xE0003FFEu, 0xCD000004u,
                                   0xCC008000u, 0x7FFFFFFEu };
        int same = 1;
        for (unsigned k = 0; k < sizeof addrs / sizeof addrs[0]; k++) {
            const uint32_t a = addrs[k];
            uint64_t res[2][12]; uint8_t ram[2][8];
            for (int hot = 0; hot < 2; hot++) {
                int n = 0; const int st0 = mmio_stores;
                for (int b = 0; b < 8; b++) { uint8_t* h = wii_translate(a + b, 1); if (h) *h = 0x5A; }   /* same start */
                mmio_last_addr = 0; mmio_last_val = 0; mmio_last_size = 0;
                if (hot) { PPC_STORE_U32_INL(a, 0xA1B2C3D4u); } else { PPC_STORE_U32(a, 0xA1B2C3D4u); }
                res[hot][n++] = mmio_last_addr ^ mmio_last_val ^ ((uint64_t)mmio_last_size << 40);
                if (hot) { PPC_STORE_U16_INL(a, 0xE5F6); PPC_STORE_U8_INL(a + 1, 0x77); }
                else     { PPC_STORE_U16(a, 0xE5F6);     PPC_STORE_U8(a + 1, 0x77); }
                res[hot][n++] = mmio_last_addr ^ mmio_last_val ^ ((uint64_t)mmio_last_size << 40);
                res[hot][n++] = hot ? PPC_LOAD_U32_INL(a) : PPC_LOAD_U32(a);
                res[hot][n++] = hot ? PPC_LOAD_U16_INL(a) : PPC_LOAD_U16(a);
                res[hot][n++] = hot ? PPC_LOAD_U8_INL(a)  : PPC_LOAD_U8(a);
                if (hot) { PPC_STORE_U64_INL(a, 0x0102030405060708ull); } else { PPC_STORE_U64(a, 0x0102030405060708ull); }
                res[hot][n++] = mmio_last_addr ^ mmio_last_val ^ ((uint64_t)mmio_last_size << 40);
                res[hot][n++] = hot ? PPC_LOAD_U64_INL(a) : PPC_LOAD_U64(a);
                res[hot][n++] = hot ? wii_load_u32_hot(a) : wii_load_u32(a);
                res[hot][n++] = (uint64_t)(mmio_stores - st0);
                for (int b = 0; b < 8; b++) { uint8_t* h = wii_translate(a + b, 1); ram[hot][b] = h ? *h : 0xEE; }
                for (; n < 12; n++) res[hot][n] = 0;
            }
            if (memcmp(res[0], res[1], sizeof res[0]) || memcmp(ram[0], ram[1], 8)) {
                same = 0; printf("FAIL hot != plain at %08X\n", a);
            }
        }
        CHECK(same);
        /* the plain helpers took every listed region (else this proves little): MEM1 end, MEM2, LC and MMIO reached */
        CHECK(wii_translate(end1 - 4, 4) != 0 && wii_translate(end1 - 2, 4) == 0 && wii_translate(0x90123456u, 4) != 0
              && wii_translate(0xE0000100u, 4) != 0 && wii_translate(0xCD000004u, 4) == 0);
    }

    /* sizes larger than a region (GX asks for whole textures, display lists and vertex arrays): the range tests
     * must not wrap. Before 2026-12-13 any size over 16 KB passed the locked cache test for every address. */
    {
        const uint32_t end1 = 0x80000000u + WII_MEM1_MAP_SIZE;
        CHECK(wii_translate(0x80000000u, 0x00100000u) == wii_mem1);              /* 1 MB in MEM1 */
        CHECK(wii_translate(0x90000000u, 0x00100000u) == wii_mem2);              /* 1 MB in MEM2 */
        CHECK(wii_translate(0x80000000u, WII_MEM1_MAP_SIZE) == wii_mem1);        /* exactly MEM1 */
        CHECK(wii_translate(0x80000000u, WII_MEM1_MAP_SIZE + 1) == 0);           /* one byte past it */
        CHECK(wii_translate(0x90000000u, WII_MEM2_SIZE) == wii_mem2);
        CHECK(wii_translate(0x90000000u, WII_MEM2_SIZE + 1) == 0);
        CHECK(wii_translate(end1 - 0x1000u, 0x00010000u) == 0);                  /* runs past MEM1 (64 KB) */
        CHECK(wii_translate(0xCC008000u, 0x00008000u) == 0);                      /* MMIO, 32 KB */
        CHECK(wii_translate(0x00000000u, 0x80000000u) == 0);                      /* 2 GB */
        CHECK(wii_translate(0xE0000000u, WII_LC_SIZE) == wii_lc);                 /* the locked cache */
        CHECK(wii_translate(0xE0000000u, WII_LC_SIZE + 1) == 0);
        CHECK(wii_translate(0xE0000100u, 0x00100000u) == 0);
        CHECK(wii_translate(0x93FFFFF0u, 0x20u) == 0);                            /* runs past MEM2 */
        CHECK(wii_translate(0x80000000u, 0xFFFFFFFFu) == 0 && wii_translate(0xFFFFFFFFu, 2) == 0);
    }

    /* the macros generated code will use */
    wii_store_u32(0x80003000, 0x01020304);
    CHECK(PPC_LOAD_U32(0x80003000) == 0x01020304);
    PPC_STORE_U16(0x80003004, 0xBEEF);
    CHECK(PPC_LOAD_U8(0x80003004) == 0xBE);

    printf("%d checks, %d failed\n", checks, fails);
    free(m1); free(m2);
    return fails ? 1 : 0;
}
