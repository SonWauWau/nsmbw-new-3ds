/* test_wii_fiber.c - fiber switching order, preserved locals, lazy start, stack depth; for both host
 * backends (ucontext default, -DWII_FIBER_THREADS = the 3DS logic on pthreads). */
#include "wii_fiber.h"
#include <stdio.h>
#include <string.h>
#include <fenv.h>
static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static WiiFiber *M, *A, *B, *C, *D, *E, *P;
static char log_[64];
static void note(char c) { size_t n = strlen(log_); if (n + 1 < sizeof log_) { log_[n] = c; log_[n + 1] = 0; } }

static void fa(void* arg)
{
    volatile int x = 42;
    volatile double d = 1.5;
    CHECK(arg == (void*)&A);
    note('a');
    wii_fiber_switch(A, B);
    note('A');
    CHECK(x == 42 && d == 1.5);         /* locals survive the switches */
    wii_fiber_switch(A, M);
    for (;;) wii_fiber_switch(A, M);
}
static void fb(void* arg) { (void)arg; note('b'); wii_fiber_switch(B, M); for (;;) wii_fiber_switch(B, M); }
static void fc(void* arg) { (void)arg; note('c'); wii_fiber_switch(C, A); for (;;) wii_fiber_switch(C, M); }

static int recurse(int n)                /* ~1 KB of stack per level */
{
    volatile char buf[1000];
    memset((char*)buf, n, sizeof buf);
    return n ? recurse(n - 1) + buf[7] : buf[3];
}
static void fd(void* arg) { (void)arg; recurse(40); for (;;) wii_fiber_switch(D, M); }
static void fe(void* arg) { (void)arg; for (;;) wii_fiber_switch(E, M); }
static volatile unsigned pings;
static void fp(void* arg) { (void)arg; for (;;) { pings++; wii_fiber_switch(P, M); } }

/* every callee-saved register and the rounding mode belong to a fiber: many live values across switches, two fibers mixed */
static WiiFiber *X, *Y;
static unsigned mixed;
static __attribute__((noinline)) unsigned long work(WiiFiber* me, WiiFiber* other, unsigned long s, double q)
{
    unsigned long a = s, b = s * 3, c = s ^ 0x55, d = s + 9, e = s * 7, f = ~s, g = s << 2, h = s >> 1;
    double p0 = q, p1 = q * 2, p2 = q + 3, p3 = q / 4, p4 = q * q, p5 = q - 1, p6 = q * 5, p7 = q + 0.5;
    for (int i = 0; i < 500; i++) {
        wii_fiber_switch(me, i % 7 ? other : M);
        a += b; b ^= c; c += d; d = d * 5 + e; e ^= f; f += g; g = g * 3 + h; h += a;
        p0 += p1 * 0.001; p1 -= p2 * 0.001; p2 += p3; p3 *= 0.99; p4 += p5; p5 -= p6 * 0.01; p6 += p7; p7 *= 1.0001;
    }
    const double sum = p0 + p1 + p2 + p3 + p4 + p5 + p6 + p7;
    unsigned long r; memcpy(&r, &sum, sizeof r);
    return a ^ b ^ c ^ d ^ e ^ f ^ g ^ h ^ r;
}
static unsigned long got[2];
static void fx(void* arg) { (void)arg; fesetround(FE_DOWNWARD); got[0] = work(X, Y, 1234567, 1.25); CHECK(fegetround() == FE_DOWNWARD); mixed++; for (;;) wii_fiber_switch(X, mixed == 2 ? M : Y); }
static void fy(void* arg) { (void)arg; CHECK(fegetround() == FE_TONEAREST); got[1] = work(Y, X, 89, 7.5); CHECK(fegetround() == FE_TONEAREST); mixed++; for (;;) wii_fiber_switch(Y, mixed == 2 ? M : X); }

int main(void)
{
    const size_t S = 128 * 1024;
    M = wii_fiber_self();
    CHECK(M == wii_fiber_self());
    A = wii_fiber_create(fa, &A, S);
    B = wii_fiber_create(fb, NULL, S);
    C = wii_fiber_create(fc, NULL, S);
    CHECK(A && B && C);
    CHECK(log_[0] == 0);                 /* nothing runs before the first switch to it */
    wii_fiber_switch(M, A);              /* a -> b -> back here */
    note('m');
    wii_fiber_switch(M, C);              /* c -> A (resumes after its first switch) -> back here */
    CHECK(strcmp(log_, "abmcA") == 0);
    if (strcmp(log_, "abmcA")) printf("  order was %s\n", log_);

    D = wii_fiber_create(fd, NULL, S);
    E = wii_fiber_create(fe, NULL, S);
    wii_fiber_switch(M, D);
    wii_fiber_switch(M, E);
    const size_t dd = wii_fiber_stack_depth(D), de = wii_fiber_stack_depth(E);
    CHECK(dd >= 40 * 1000 && dd < S);    /* 41 frames of >= 1000 bytes */
    CHECK(de < 8192);                    /* idle fiber: shallow */
    CHECK(wii_fiber_stack_depth(M) == 0);
    printf("  stack depth: recursing fiber %zu B, idle fiber %zu B\n", dd, de);

    P = wii_fiber_create(fp, NULL, S);
    for (int i = 0; i < 2000; i++) wii_fiber_switch(M, P);
    CHECK(pings == 2000);

    X = wii_fiber_create(fx, NULL, S); Y = wii_fiber_create(fy, NULL, S);
    for (int i = 0; i < 20000 && mixed < 2; i++) wii_fiber_switch(M, i & 1 ? Y : X);
    CHECK(mixed == 2 && fegetround() == FE_TONEAREST);
    const unsigned long m0 = got[0], m1 = got[1];
    got[0] = got[1] = 0; mixed = 0;                 /* the same two again, one after the other: same results */
    X = wii_fiber_create(fx, NULL, S);
    Y = M;                                          /* "the other one" is the main fiber now */
    for (int i = 0; i < 20000 && !mixed; i++) wii_fiber_switch(M, X);
    CHECK(got[0] == m0 && m1 != 0);

    printf("wii_fiber (%s): %d checks, %d failed\n", wii_fiber_backend(), checks, failed);
    return failed != 0;
}
