/* inside.h - the CIA with the game's files inside (build_3ds.sh FULL=1, 2026-12-24): what the arguments name as main.dol and as the folders of
 * --disc, --rels and --nand is then in the CIA (romfs:/), read only. Saves, log.txt and args.txt stay in sdmc:/nsmbw. Host-tested: test_inside.c */
#ifndef INSIDE_H
#define INSIDE_H
#include <stdio.h>
#include <string.h>
#define INSIDE_ROOT "romfs:/"
/* only the names the SD folder uses (make_sd.sh): another folder in args.txt is meant to be on the card. buf: at least 32 bytes */
static inline char* inside_arg(const char* before, char* arg, char* buf)
{
    static const char* const f[3][2] = {{"--disc", "disc"}, {"--rels", "rels"}, {"--nand", "nand"}};
    int in = !strcmp(arg, "main.dol");
    for (int k = 0; k < 3; k++) in |= before && !strcmp(before, f[k][0]) && !strcmp(arg, f[k][1]);
    if (!in) return arg;
    snprintf(buf, 32, INSIDE_ROOT "%s", arg);
    return buf;
}
#endif
