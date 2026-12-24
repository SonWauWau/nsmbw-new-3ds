/* wii_words.h - blocks of 32-bit words: compare, zero, copy, hash (2026-12-22, the GX thread).
 *
 * newlib's memset / memcmp and the plain loops work word by word (4-5 instructions a word); on the world map ~17% of the GX
 * thread went there. The ARM versions use ldm / stm (4 or 8 words at a time: ~2 instructions a word, and the ARM11 loads two
 * words a cycle). All pointers 4-aligned. The portable versions give the same results; test_wii_words.c checks them, and
 * wii_words_check() compares both on the machine that runs (3DS start-up log line "word blocks").
 * Header only: wii_gx.c is built alone by many tests.
 */
#ifndef WII_WORDS_H
#define WII_WORDS_H
#include <stdint.h>

/* wii_words_same: 1 = n words equal. wii_words_zero. wii_vec4_diff: groups of 4 words: index of the first of n that differs,
 * from i on; n if none. wii_words_hash: to find a slot with (the hit is compared in full); any single word changes it. */
static __attribute__((noinline, unused)) int wii_words_same_c(const void* a, const void* b, unsigned n)
{
    const uint32_t *p = a, *q = b;
    for (unsigned i = 0; i < n; i++) if (p[i] != q[i]) return 0;
    return 1;
}
static __attribute__((noinline, unused)) void wii_words_zero_c(void* p_, unsigned n) { volatile uint32_t* p = p_; for (unsigned i = 0; i < n; i++) p[i] = 0; }
static __attribute__((noinline, unused)) unsigned wii_vec4_diff_c(const void* a, const void* b, unsigned i, unsigned n)
{
    const uint32_t *p = a, *q = b;
    for (; i < n; i++) if (p[4 * i] != q[4 * i] || p[4 * i + 1] != q[4 * i + 1] || p[4 * i + 2] != q[4 * i + 2] || p[4 * i + 3] != q[4 * i + 3]) return i;
    return n;
}
/* two lanes, so the multiplications of neighbouring words do not wait for each other */
static __attribute__((noinline, unused)) uint32_t wii_words_hash_c(uint32_t h, const void* p_, unsigned n)
{
    const uint32_t* p = p_;
    uint32_t a = h ^ 0x811C9DC5u, b = h + 0x9E3779B9u;
    const uint32_t k = 0x01000193u;
    for (; n >= 2; n -= 2, p += 2) { a = a * k + p[0]; b = b * k + p[1]; }
    if (n) a = a * k + p[0];
    return a ^ (b << 13 | b >> 19) ^ a >> 15;
}

#if defined(__arm__) && !defined(__thumb__)
/* volatile: without it GCC drops wii_words_zero's loop (its outputs are not used), found by wii_words_check on 2026-12-22 */
static __attribute__((noinline, unused)) int wii_words_same(const void* a, const void* b, unsigned n)
{
    const uint32_t *p = a, *q = b;
    for (; n & 3; n--) if (*p++ != *q++) return 0;
    if (!n) return 1;
    int r;
    __asm__ __volatile__("1: ldmia %[p]!, {r4, r5, r6, r7}\n\t"
            "ldmia %[q]!, {r8, r9, r12, lr}\n\t"
            "cmp r4, r8\n\t"
            "cmpeq r5, r9\n\t"
            "cmpeq r6, r12\n\t"
            "cmpeq r7, lr\n\t"
            "bne 2f\n\t"
            "subs %[n], %[n], #4\n\t"
            "bne 1b\n"
            "2: moveq %[r], #1\n\t"
            "movne %[r], #0\n\t"
            : [p] "+r" (p), [q] "+r" (q), [n] "+r" (n), [r] "=r" (r) :
            : "r4", "r5", "r6", "r7", "r8", "r9", "r12", "lr", "cc", "memory");
    return r;
}
static __attribute__((noinline, unused)) void wii_words_zero(void* p_, unsigned n)
{
    uint32_t* p = p_;
    for (; n & 7; n--) *p++ = 0;
    if (!n) return;
    __asm__ __volatile__("mov r4, #0\n\tmov r5, #0\n\tmov r6, #0\n\tmov r7, #0\n\tmov r8, #0\n\tmov r9, #0\n\tmov r12, #0\n\tmov lr, #0\n"
            "1: subs %[n], %[n], #8\n\t"
            "stmia %[p]!, {r4, r5, r6, r7, r8, r9, r12, lr}\n\t"
            "bne 1b\n\t"
            : [p] "+r" (p), [n] "+r" (n) :
            : "r4", "r5", "r6", "r7", "r8", "r9", "r12", "lr", "cc", "memory");
}
static __attribute__((noinline, unused)) unsigned wii_vec4_diff(const void* a, const void* b, unsigned i, unsigned n)
{
    if (i >= n) return n;
    const uint32_t *p = (const uint32_t*)a + 4 * i, *q = (const uint32_t*)b + 4 * i;
    unsigned left = n - i;
    __asm__ __volatile__("1: ldmia %[p]!, {r4, r5, r6, r7}\n\t"
            "ldmia %[q]!, {r8, r9, r12, lr}\n\t"
            "cmp r4, r8\n\t"
            "cmpeq r5, r9\n\t"
            "cmpeq r6, r12\n\t"
            "cmpeq r7, lr\n\t"
            "bne 2f\n\t"
            "subs %[n], %[n], #1\n\t"
            "bne 1b\n"
            "2:\n\t"
            : [p] "+r" (p), [q] "+r" (q), [n] "+r" (left) :
            : "r4", "r5", "r6", "r7", "r8", "r9", "r12", "lr", "cc", "memory");
    return n - left;                             /* left: the vectors from the different one on; 0: none */
}
static __attribute__((noinline, unused)) uint32_t wii_words_hash(uint32_t h, const void* p_, unsigned n)
{
    const uint32_t* p = p_;
    uint32_t a = h ^ 0x811C9DC5u, b = h + 0x9E3779B9u;
    const uint32_t k = 0x01000193u;
    unsigned m = n >> 2;
    if (m)
        __asm__ __volatile__("1: ldmia %[p]!, {r4, r5, r6, r7}\n\t"
                "mla %[a], %[k], %[a], r4\n\t"
                "mla %[b], %[k], %[b], r5\n\t"
                "subs %[m], %[m], #1\n\t"
                "mla %[a], %[k], %[a], r6\n\t"
                "mla %[b], %[k], %[b], r7\n\t"
                "bne 1b\n\t"
                : [p] "+r" (p), [a] "+r" (a), [b] "+r" (b), [m] "+r" (m) : [k] "r" (k)
                : "r4", "r5", "r6", "r7", "cc", "memory");
    n &= 3;
    for (; n >= 2; n -= 2, p += 2) { a = a * k + p[0]; b = b * k + p[1]; }
    if (n) a = a * k + p[0];
    return a ^ (b << 13 | b >> 19) ^ a >> 15;
}
#else
static __attribute__((noinline, unused)) int wii_words_same(const void* a, const void* b, unsigned n) { return wii_words_same_c(a, b, n); }
static __attribute__((noinline, unused)) void wii_words_zero(void* p, unsigned n) { wii_words_zero_c(p, n); }
static __attribute__((noinline, unused)) unsigned wii_vec4_diff(const void* a, const void* b, unsigned i, unsigned n) { return wii_vec4_diff_c(a, b, i, n); }
static __attribute__((noinline, unused)) uint32_t wii_words_hash(uint32_t h, const void* p, unsigned n) { return wii_words_hash_c(h, p, n); }
#endif

static __attribute__((noinline, unused)) unsigned wii_words_check(unsigned* checks)
{
    static uint32_t a[136], b[136];
    uint32_t s = 12345; unsigned bad = 0, done = 0;
    #define CHK(x) do { done++; if (!(x)) bad++; } while (0)
    for (unsigned n = 0; n <= 100; n++)
        for (unsigned t = 0; t < 6; t++) {
            for (unsigned i = 0; i < 136; i++) { s = s * 1664525u + 1013904223u; a[i] = b[i] = s; }
            const unsigned at = t == 0 ? 999 : t == 1 ? 0 : t == 2 ? n - 1 : (s >> 8) % (n + 1);      /* the word that differs */
            if (at < 128) b[1 + at] ^= t == 5 ? 0x80000000u : 1u << (s & 31);
            CHK(wii_words_same(a + 1, b + 1, n) == wii_words_same_c(a + 1, b + 1, n));
            CHK(wii_words_same(a + 1, b + 1, n) == !(at < n));
            for (unsigned i = 0; i <= n / 4; i += 1 + n / 16) CHK(wii_vec4_diff(a + 1, b + 1, i, n / 4) == wii_vec4_diff_c(a + 1, b + 1, i, n / 4));
            CHK(wii_words_hash(n, a + 1, n) == wii_words_hash_c(n, a + 1, n));
            CHK((wii_words_hash(7, a + 1, n) != wii_words_hash(7, b + 1, n)) == (at < n));
            const uint32_t before = b[0], after = b[1 + n];
            wii_words_zero(b + 1, n);
            unsigned z = 0; for (unsigned i = 0; i < n; i++) z |= b[1 + i];
            CHK(!z && b[0] == before && b[1 + n] == after);
        }
    #undef CHK
    if (checks) *checks = done;
    return bad;
}
#endif
