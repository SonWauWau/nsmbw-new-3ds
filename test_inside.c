/* test_inside.c - inside.h: which arguments mean the files in the CIA. gcc -std=gnu11 -I3ds/launcher/source test_inside.c */
#include "inside.h"
static int fails, n;
static void is(const char* before, const char* arg, const char* want)
{
    char a[64], b[32]; strcpy(a, arg); n++;
    const char* r = inside_arg(before, a, b);
    if (strcmp(r, want)) { fails++; printf("FAIL: %s %s -> %s, not %s\n", before ? before : "", arg, r, want); }
}
int main(void)
{
    is(NULL, "main.dol", "romfs:/main.dol"); is("--disc", "disc", "romfs:/disc"); is("--rels", "rels", "romfs:/rels"); is("--nand", "nand", "romfs:/nand");
    is("--saves", "saves", "saves"); is("--saves", "disc", "disc"); is("--disc", "disc_14", "disc_14"); is("--disc", "nand", "nand"); is(NULL, "disc", "disc");
    is("--timeout", "0", "0"); is("--press", "A@300", "A@300"); is("--disc", "romfs:/disc", "romfs:/disc");
    printf("inside.h: %d checks, %d failed\n", n, fails); return fails != 0;
}
