/* Hook registry: sorting, lookup, hash verification (match, mismatch, duplicate), first-call report. */
#include "wii_hooks.h"
#include "wii_mem.h"
#include <stdio.h>

static uint8_t m1[WII_MEM1_MAP_SIZE], m2[64u << 20];
static int checks, failed, firsts;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static void on_first(const WiiHook* h) { (void)h; firsts++; }

int main(void)
{
    static WiiHook a = { 0x80002000u, "a", 8, 0, "", 0, 0 }, b = { 0x80001000u, "b", 8, 0, "", 0, 0 },
                   dup = { 0x80001000u, "dup", 8, 0, "", 0, 0 };
    wii_mem_init(m1, m2);
    wii_store_u32(0x80001000u, 0x4E800020u);
    wii_store_u32(0x80002000u, 0x38600000u);
    a.fnv = wii_fnv1a_guest(0x80002000u, 8);
    b.fnv = wii_fnv1a_guest(0x80001000u, 8);
    dup.fnv = b.fnv;
    wii_hook_register(&b);
    wii_hook_register(&a);
    CHECK(wii_hook_count() == 2 && wii_hooks_verify(0) == 0);
    CHECK(wii_hook_first() == &b && b.next == &a && wii_hook_find(0x80002000u) == &a && !wii_hook_find(0x80003000u));
    wii_store_u8(0x80002007u, 1);
    CHECK(wii_hooks_verify(0) == 1);
    wii_store_u8(0x80002007u, 0);
    wii_hook_register(&dup);
    CHECK(wii_hooks_verify(0) == 1);
    wii_hook_first_call = on_first;
    wii_hook_called(&a); wii_hook_called(&a);
    CHECK(firsts == 1 && a.calls == 2);
    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
