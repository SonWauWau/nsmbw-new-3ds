/* Tests wii_lz.c on hand-assembled type 0x11 streams, one per token form and per refusal. Proves the decoder
 * follows the format as written in wii_lz.h; agreement with the game's decoder is checked on real data by
 * rel_lz_check (HANDOFF.md, REL step). */
#include "wii_lz.h"
#include <stdio.h>
#include <string.h>

static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static const char* dec(const uint8_t* in, size_t n, uint8_t* out, uint32_t size) { return wii_lz11_decode(in, n, out, size); }

int main(void)
{
    uint8_t out[0x400];
    size_t hl;
    unsigned i;
    { /* literals + 2-byte reference (len 6, dist 3, overlapping) */
        static const uint8_t s[] = { 0x11, 10, 0, 0, 0x10, 'A', 'B', 'C', 0x50, 0x02, 'X' };
        CHECK(wii_lz11_size(s, sizeof s, &hl) == 10 && hl == 4);
        CHECK(!dec(s, sizeof s, out, 10) && !memcmp(out, "ABCABCABCX", 10));
        CHECK(dec(s, sizeof s - 1, out, 10) != NULL);                      /* truncated */
    }
    { /* 3-byte form: 'A' + ref len 0x20 dist 1 */
        static const uint8_t s[] = { 0x11, 0x21, 0, 0, 0x40, 'A', 0x00, 0xF0, 0x00 };
        int ok = !dec(s, sizeof s, out, 0x21);
        for (i = 0; i < 0x21; i++) ok &= out[i] == 'A';
        CHECK(ok);
    }
    { /* 4-byte form: 'B' + ref len 0x200 dist 1, then the 32-bit size header variant of the same */
        static const uint8_t s[] = { 0x11, 0x01, 0x02, 0, 0x40, 'B', 0x10, 0x0E, 0xF0, 0x00 };
        static const uint8_t l[] = { 0x11, 0, 0, 0, 0x01, 0x02, 0, 0, 0x40, 'B', 0x10, 0x0E, 0xF0, 0x00 };
        int ok = !dec(s, sizeof s, out, 0x201);
        for (i = 0; i < 0x201; i++) ok &= out[i] == 'B';
        CHECK(ok);
        CHECK(wii_lz11_size(l, sizeof l, &hl) == 0x201 && hl == 8);
        memset(out, 0, sizeof out);
        ok = !dec(l, sizeof l, out, 0x201);
        for (i = 0; i < 0x201; i++) ok &= out[i] == 'B';
        CHECK(ok);
    }
    { /* 9 literals: a second flag byte; distance with the high nibble used (dist 0x101) */
        static const uint8_t s[] = { 0x11, 9, 0, 0, 0x00, '1', '2', '3', '4', '5', '6', '7', '8', 0x00, '9', 0, 0 };
        CHECK(!dec(s, sizeof s, out, 9) && !memcmp(out, "123456789", 9));   /* 2 padding bytes allowed */
        static const uint8_t t[] = { 0x11, 9, 0, 0, 0x00, '1', '2', '3', '4', '5', '6', '7', '8', 0x00, '9', 0, 0, 0, 0 };
        CHECK(dec(t, sizeof t, out, 9) != NULL);                            /* 4 trailing bytes: not padding */
        uint8_t big[0x120];
        uint8_t u[4 + 0x120 + 0x120 / 8 + 8];
        size_t k = 0, j;
        u[k++] = 0x11; u[k++] = 0x23; u[k++] = 0x01; u[k++] = 0;            /* 0x123 bytes */
        for (j = 0; j < 0x120; j++) { if (j % 8 == 0) u[k++] = 0; big[j] = (uint8_t)(j * 13); u[k++] = big[j]; }
        u[k++] = 0x80; u[k++] = 0x21; u[k++] = 0x00;                        /* len 3, dist 0x101 */
        CHECK(!dec(u, k, out, 0x123) && !memcmp(out, big, 0x120) && !memcmp(out + 0x120, big + 0x1F, 3));
    }
    { /* refusals */
        static const uint8_t before[] = { 0x11, 4, 0, 0, 0x40, 'A', 0x20, 0x01 };       /* dist 2 with 1 byte out */
        static const uint8_t over[] = { 0x11, 4, 0, 0, 0x40, 'A', 0x50, 0x00 };          /* len 6 > 3 left */
        static const uint8_t lz10[] = { 0x10, 4, 0, 0, 0x00, 'A', 'B', 'C', 'D' };
        CHECK(dec(before, sizeof before, out, 4) && strstr(dec(before, sizeof before, out, 4), "before the start"));
        CHECK(dec(over, sizeof over, out, 4) && strstr(dec(over, sizeof over, out, 4), "past the declared size"));
        CHECK(wii_lz11_size(lz10, sizeof lz10, &hl) == 0 && dec(lz10, sizeof lz10, out, 4) != NULL);
        CHECK(dec(before, sizeof before, out, 5) != NULL);                            /* size mismatch */
    }
    printf("LZ11 decoder: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
