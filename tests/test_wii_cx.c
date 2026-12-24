/* test_wii_cx.c - wii_cx.h against the guest's own CXGetUncompressedSize, instruction by instruction (801D8150). gcc test_wii_cx.c */
#include "wii_cx.h"
#include <stdio.h>
static uint32_t rotl(uint32_t v, unsigned n) { return n ? v << n | v >> (32 - n) : v; }
static uint32_t mask(unsigned b, unsigned e) { return (0xFFFFFFFFu >> b) & (0xFFFFFFFFu << (31 - e)); }
static uint32_t rlwinm(uint32_t s, unsigned n, unsigned b, unsigned e) { return rotl(s, n) & mask(b, e); }
static uint32_t rlwimi(uint32_t a, uint32_t s, unsigned n, unsigned b, unsigned e) { return (rotl(s, n) & mask(b, e)) | (a & ~mask(b, e)); }
static uint32_t swap(uint32_t r5) { uint32_t r4 = rlwinm(r5, 8, 8, 15), r0 = rlwinm(r5, 24, 16, 23); r4 = rlwimi(r4, r5, 24, 0, 7); r0 = rlwimi(r0, r5, 8, 24, 31); return r4 | r0; }
int main(void)
{
    unsigned long n = 0, bad = 0; uint32_t s = 1;
    for (int i = 0; i < 2000000; i++) {
        s = s * 1664525u + 1013904223u; uint32_t w0 = s; s = s * 1664525u + 1013904223u; const uint32_t w1 = s;
        if (i % 5 == 0) w0 &= 0xFF000000u;               /* the long form */
        uint32_t want = rlwinm(swap(w0), 24, 8, 31); if (!want) want = swap(w1);
        n++; bad += wii_cx_size(w0, w1) != want;
    }
    n++; bad += wii_cx_size(0x11000008u, 0) != 0x80000u; /* LZ, 512 KB: a tile sheet */
    printf("wii_cx: %lu checks, %lu failed\n", n, bad);
    return bad != 0;
}
