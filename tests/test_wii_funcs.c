#include "wii_funcs.h"
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; if (fails < 20) printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static jmp_buf jb; static uint32_t missed;
static void* on_miss(uint32_t g) { missed = g; longjmp(jb, 1); }
static uint32_t rng = 2463534242u;
static uint32_t xs(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

int main(void)
{
    enum { N = 60000 };
    uint32_t* g = malloc(N * sizeof *g); void** h = malloc(N * sizeof *h);
    size_t i;
    for (i = 0; i < N; i++) { g[i] = 0x80004000u + (uint32_t)(N - 1 - i) * 0x40u; h[i] = (void*)(uintptr_t)(0x1000 + i); } /* reverse order on purpose */
    CHECK(wii_funcs_init(g, h, N));
    CHECK(wii_funcs_count() == N);
    for (i = 0; i < N; i++) CHECK(wii_func_lookup(g[i]) == h[i]);
    for (i = 0; i < 300000; i++) {                       /* random hits, twice to exercise the cache */
        size_t k = xs() % N;
        CHECK(wii_func_lookup(g[k]) == h[k]);
        CHECK(wii_func_find(g[k] + 4) == NULL);          /* inside a function but not an entry */
    }
    CHECK(wii_func_find(0x80000000u) == NULL);           /* below the table */
    CHECK(wii_func_find(0xFFFFFFFCu) == NULL);           /* above */
    CHECK(wii_func_find(1) == NULL);                     /* the cache sentinel value */
    /* cache collision: two addresses that map to the same slot */
    CHECK(wii_func_lookup(0x80004000u) == h[N - 1]);
    for (int s = 14; s <= 16; s++) {
        CHECK(wii_func_lookup(0x80004000u + (1u << s)) == h[N - 1 - (1u << s) / 0x40]);
        CHECK(wii_func_lookup(0x80004000u) == h[N - 1]);
    }
    /* missing hook */
    wii_func_missing_hook = on_miss;
    if (!setjmp(jb)) { wii_func_lookup(0x80004004u); CHECK(0); } else CHECK(missed == 0x80004004u);
    {   /* odd targets reach the hook even with an empty cache, never a NULL call */
        static const uint32_t odd[] = { 0, 1, 2, 4, 0xFFFFFFFCu, 0xFFFFFFFFu };
        CHECK(wii_funcs_init(g, h, N));
        for (volatile int k = 0; k < 6; k++) { missed = 0x12345678u; if (!setjmp(jb)) { wii_func_lookup(odd[k]); CHECK(0); } else CHECK(missed == odd[k]); }
    }
    /* duplicates: last registration wins, re-init resets the cache */
    {
        uint32_t dg[4] = { 0x80001000u, 0x80002000u, 0x80001000u, 0x80001000u };
        void* dh[4] = { (void*)1, (void*)2, (void*)3, (void*)4 };
        CHECK(wii_funcs_init(dg, dh, 4));
        CHECK(wii_funcs_count() == 2);
        CHECK(wii_func_find(0x80001000u) == (void*)4 && wii_func_find(0x80002000u) == (void*)2);
        CHECK(wii_func_find(g[5]) == NULL);              /* old table gone, cache flushed */
    }
    CHECK(wii_funcs_init(NULL, NULL, 0) && wii_func_find(0x80001000u) == NULL);
    printf("%d checks, %d failed\n", checks, fails);
    free(g); free(h);
    return fails ? 1 : 0;
}
