/*
 * wii_os_dump.h - prints the guest OS's own thread list (diagnostics for stops, no side effects).
 * Reads RVL SDK structures in guest RAM. Offsets were read from this game's SDK code (OSThread:
 * state u16 @0x2C8, suspend @0x2CC, priority @0x2D0, queue @0x2DC, linkActive.next @0x2FC; low memory
 * 0x800000DC active-queue head, 0x800000E4 current thread), see the comments in wii_os_dump.c.
 */
#ifndef WII_OS_DUMP_H
#define WII_OS_DUMP_H
#include <stdint.h>
#include <stdio.h>
#ifdef __cplusplus
extern "C" {
#endif
/* name(addr) returns a label for a guest code address (e.g. "sub_X+0x10"); may be NULL. */
void wii_os_dump_threads(FILE* out, const char* (*name)(uint32_t addr));
#ifdef __cplusplus
}
#endif
#endif
