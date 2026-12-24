/* GCC fallback for the clang rotate builtins (wii_ps.h): compiled with gcc (no __clang__) so the macros are used,
 * compared against a bit-by-bit reference for every shift 0..31 / 0..63. */
#include "wii_ps.h"
#include <stdio.h>
static int bad, ok;
#define CHECK(c) do { if (c) ok++; else { bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static uint32_t ref32(uint32_t x, unsigned n) { uint32_t r = 0; for (unsigned i = 0; i < 32; i++) if (x >> i & 1) r |= 1u << ((i + n) % 32); return r; }
static uint64_t ref64(uint64_t x, unsigned n) { uint64_t r = 0; for (unsigned i = 0; i < 64; i++) if (x >> i & 1) r |= 1ull << ((i + n) % 64); return r; }
int main(void)
{
#ifdef __clang__
    printf("built with clang: the builtins are native, nothing to test\\n"); return 1;
#endif
    const uint32_t xs[] = { 0x80000001u, 0x12345678u, 0xFFFFFFFFu, 0, 0xDEADBEEFu };
    for (unsigned k = 0; k < 5; k++)
        for (unsigned n = 0; n < 32; n++) CHECK(__builtin_rotateleft32(xs[k], n) == ref32(xs[k], n));
    for (unsigned n = 0; n < 64; n++) CHECK(__builtin_rotateleft64(0x8000000012345601ull, n) == ref64(0x8000000012345601ull, n));
    CHECK(__builtin_rotateleft32(0x12345678u, 40) == ref32(0x12345678u, 8));          /* n taken mod 32 like rlwnm & 0x1F */
    int8_t neg = -1; CHECK(__builtin_rotateleft32(0x1u, (uint8_t)neg & 0x1F) == 0x80000000u); /* emitted form: r.u8 & 0x1F */
    printf("gcc rotate compat: %d checks, %d failed\n", ok + bad, bad);
    return bad != 0;
}
