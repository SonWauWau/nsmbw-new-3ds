/* memtest v2: does NSMBW's guest RAM fit next to the recompiled code on this (emulated) 3DS?
 * v1 (2026-12-12) was wrong: GCC -O2 deleted the malloc/free pair in largest_left() and assumed success,
 * so it printed "largest malloc 511.9 MB" and "FITS". v2 calls malloc through a volatile pointer.
 * v2 also reserves a 38.9 MB zeroed .bss block as a stand-in for the recompiled code (38.9 MB ARM text,
 * measured with devkitARM), so the heap libctru gets is what the real port would get, and asks for a
 * 12 MB linear heap (a guess for citro3d command/vertex/texture buffers + framebuffers + ndsp) instead of
 * libctru's default 32 MB.
 * Then it reserves the guest RAM: MEM1 + module RAM 30 MB, MEM2 64 MB, else the 52 MB the game uses. */
#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MB(x) ((double)(x) / 1048576.0)
static const u32 MEM1_MODRAM = 0x01E00000, MEM2_FULL = 0x04000000, MEM2_USED = 0x033E3000 + 0x10000;
#define CODE_BYTES 0x026E7000u                 /* 38.9 MB, page-rounded */
static const double RUNTIME_MB = 8.0;          /* host runtime: stacks, fibers, tables (a guess) */

u32 __ctru_linear_heap_size = 12u << 20;       /* libctru: heap = what is left after this */

__attribute__((used, aligned(4096))) static u8 code_standin[CODE_BYTES];
static void* (*volatile vmalloc)(size_t) = malloc;   /* volatile: GCC cannot elide or assume success */

static void* try_alloc(u32 size)            /* malloc + touch every page */
{
    u8* p = vmalloc(size);
    if (p) for (u32 i = 0; i < size; i += 4096) ((volatile u8*)p)[i] = 1;
    return p;
}

static u32 largest_left(void)               /* biggest single malloc still possible, 64 KB steps */
{
    u32 lo = 0, hi = 256u << 20;
    while (hi - lo > 0x10000) {
        u32 mid = lo + (hi - lo) / 2;
        void* p = vmalloc(mid);
        if (p) { free(p); lo = mid; } else hi = mid;
    }
    return lo;
}

static void commit_limit(s64* limit, s64* cur)  /* what libctru itself sizes the heaps from */
{
    Handle h = 0;
    ResourceLimitType t = RESLIMIT_COMMIT;
    *limit = *cur = -1;
    if (R_FAILED(svcGetResourceLimit(&h, CUR_PROCESS_HANDLE))) return;
    svcGetResourceLimitLimitValues(limit, h, &t, 1);
    svcGetResourceLimitCurrentValues(cur, h, &t, 1);
    svcCloseHandle(h);
}

int main(void)
{
    gfxInitDefault();
    consoleInit(GFX_TOP, NULL);
    for (u32 i = 0; i < CODE_BYTES; i += 4096) ((volatile u8*)code_standin)[i] = 1;
    bool n3ds = false;
    APT_CheckNew3DS(&n3ds);
    s64 lim, cur;
    commit_limit(&lim, &cur);
    printf("NSMBW port memtest v2 (2026-12-12)\n\n");
    printf("console: %s, app memtype %lu\n", n3ds ? "New 3DS" : "Old 3DS", osGetApplicationMemType());
    printf("commit limit %.1f MB, used %.1f MB\n", MB(lim), MB(cur));
    printf("code stand-in %.1f MB at %08lX\n", MB(CODE_BYTES), (u32)code_standin);
    printf("heap %.1f MB, linear heap %.1f MB\n\n", MB(envGetHeapSize()), MB(envGetLinearHeapSize()));

    u32 before = largest_left();
    printf("largest malloc at start: %.1f MB\n", MB(before));
    void* m1 = try_alloc(MEM1_MODRAM);
    printf("MEM1+module RAM 30.0 MB: %s\n", m1 ? "OK" : "FAILED");
    u32 m2size = MEM2_FULL;
    void* m2 = m1 ? try_alloc(m2size) : NULL;
    printf("MEM2 64.0 MB: %s\n", m2 ? "OK" : "FAILED");
    if (m1 && !m2) {
        m2size = MEM2_USED;
        m2 = try_alloc(m2size);
        printf("MEM2 %.1f MB: %s\n", MB(m2size), m2 ? "OK" : "FAILED");
    }
    u32 after = largest_left();
    printf("largest malloc left: %.1f MB\n\n", MB(after));
    if (m1 && m2)
        printf("runtime needs ~%.0f MB (guess)\n-> %s (%.1f MB)\n", RUNTIME_MB,
               MB(after) >= RUNTIME_MB ? "FITS" : "DOES NOT FIT", MB(after) - RUNTIME_MB);
    else
        printf("-> guest RAM does NOT fit:\n   short by %.1f MB for 30+%.1f MB\n",
               MB(MEM1_MODRAM) + MB(MEM2_USED) - MB(before), MB(MEM2_USED));
    printf("\nPress START to exit.\n");
    while (aptMainLoop()) {
        hidScanInput();
        if (hidKeysDown() & KEY_START) break;
        gfxFlushBuffers(); gfxSwapBuffers(); gspWaitForVBlank();
    }
    free(m2); free(m1);
    gfxExit();
    return 0;
}
