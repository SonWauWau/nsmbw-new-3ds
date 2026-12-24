#define _POSIX_C_SOURCE 200809L
/* test_wii_isfs.c - save-folder NAND (wii_isfs.c) and the /dev/fs requests of wii_ios.c, with the request layouts
 * read from the game's SDK (ISFS_* wrappers 80226740..80227970). Synthetic folder build/t_isfs_dir, no game data. */
#include "wii_ios.h"
#include "wii_isfs.h"
#include "wii_mem.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static uint8_t m1[WII_MEM1_MAP_SIZE], m2[64u << 20];
static int checks, failed, fatals;
static char last[300], logl[300];
static void on_fatal(const char* why) { fatals++; snprintf(last, sizeof last, "%s", why); }
static void on_log(const char* l) { snprintf(logl, sizeof logl, "%s", l); }
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s (last fatal: %s)\n", __LINE__, #c, last); } } while (0)

#define ROOT "build/t_isfs_dir"
#define T "/title/00010000/534d4e45"
static void put(uint32_t addr, const char* s) { do wii_store_u8(addr++, (uint8_t)*s); while (*s++); }
static long host_size(const char* nand)
{
    char p[300]; struct stat st;
    snprintf(p, sizeof p, ROOT "%s", nand);
    return stat(p, &st) ? -1 : (long)st.st_size;
}
static int host_exists(const char* nand) { char p[300]; struct stat st; snprintf(p, sizeof p, ROOT "%s", nand); return !stat(p, &st); }

static WiiIosResult r;
static int call(int cmd, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5)
{
    const uint32_t a[8] = { a0, a1, a2, a3, a4, a5, 0, 0 };
    return wii_ios_call(cmd, 0, a, &r);
}
/* guest scratch: 0x80010000 path, 0x80010100 vector, 0x80010200 76/128-byte block, 0x80010300 out, 0x80020000 data */
#define PATH 0x80010000u
#define VEC  0x80010100u
#define BLK  0x80010200u
#define OUT  0x80010300u
#define DATA 0x80020000u
static int32_t readdir_count(uint32_t fs, const char* p, uint32_t* n)
{
    put(PATH, p);
    wii_store_u32(VEC, PATH); wii_store_u32(VEC + 4, 64); wii_store_u32(VEC + 8, OUT); wii_store_u32(VEC + 12, 4);
    wii_store_u32(OUT, 0xAAAAAAAAu);
    if (!call(WII_IOS_IOCTLV, fs, 4, 1, 1, VEC, 0)) return 999;
    *n = wii_load_u32(OUT);
    return (int32_t)r.r3;
}
static int32_t usage(uint32_t fs, const char* p, uint32_t* b, uint32_t* i)
{
    put(PATH, p);
    wii_store_u32(VEC, PATH); wii_store_u32(VEC + 4, 64); wii_store_u32(VEC + 8, OUT); wii_store_u32(VEC + 12, 4);
    wii_store_u32(VEC + 16, OUT + 4); wii_store_u32(VEC + 20, 4);
    if (!call(WII_IOS_IOCTLV, fs, 12, 1, 2, VEC, 0)) return 999;
    *b = wii_load_u32(OUT); *i = wii_load_u32(OUT + 4);
    return (int32_t)r.r3;
}
static int32_t create(uint32_t fs, int dir, const char* p, uint8_t op, uint8_t gp, uint8_t xp, uint8_t at)
{
    int k;
    for (k = 0; k < 76; k++) wii_store_u8(BLK + k, 0xCC);            /* owner/group not written by the SDK */
    put(BLK + 6, p);
    wii_store_u8(BLK + 70, op); wii_store_u8(BLK + 71, gp); wii_store_u8(BLK + 72, xp); wii_store_u8(BLK + 73, at);
    if (!call(WII_IOS_IOCTL, fs, dir ? 3 : 9, BLK, 76, 0, 0)) return 999;
    return (int32_t)r.r3;
}
static int32_t getattr(uint32_t fs, const char* p)
{
    put(PATH, p);
    memset(m1 + (OUT & 0x1FFFFFF), 0xEE, 76);
    if (!call(WII_IOS_IOCTL, fs, 6, PATH, 64, OUT, 76)) return 999;
    return (int32_t)r.r3;
}
static int32_t ren(uint32_t fs, const char* from, const char* to)
{
    put(BLK, from); put(BLK + 64, to);
    if (!call(WII_IOS_IOCTL, fs, 8, BLK, 128, 0, 0)) return 999;
    return (int32_t)r.r3;
}
static int32_t del(uint32_t fs, const char* p)
{
    put(PATH, p);
    if (!call(WII_IOS_IOCTL, fs, 7, PATH, 64, 0, 0)) return 999;
    return (int32_t)r.r3;
}
static int32_t open_(const char* p, uint32_t mode)
{
    put(PATH, p);
    if (!call(WII_IOS_OPEN, PATH, mode, 0, 0, 0, 0)) return 999;
    return (int32_t)r.r3;
}

static void host_put(const char* rel, const char* text)
{
    char p[300]; FILE* f;
    snprintf(p, sizeof p, ROOT "%s", rel);
    if ((f = fopen(p, "wb"))) { fputs(text, f); fclose(f); }
}
static int host_is(const char* rel, const char* text)
{
    char p[300], b[64] = ""; FILE* f;
    snprintf(p, sizeof p, ROOT "%s", rel);
    if (!(f = fopen(p, "rb"))) return 0;
    b[fread(b, 1, sizeof b - 1, f)] = 0; fclose(f);
    return !strcmp(b, text);
}
int main(int argc, char** argv)
{
    char host[300];
    uint32_t n, b, in, fs;
    int32_t fd, fd2;
    int k;
    FILE* f;
    WiiIsfsAttr at;
    (void)argv;
    wii_isfs_test_fat = argc > 1;                       /* any argument: renames as on the 3DS */
    wii_mem_init(m1, m2);
    wii_ios_fatal_hook = on_fatal;
    wii_ios_log_hook = on_log;
    if (system("rm -rf " ROOT " && mkdir -p " ROOT "/tmp/old/deep && touch " ROOT "/tmp/old/deep/x " ROOT "/tmp/y")) return 2;

    /* ---- wii_isfs unit ---- */
    CHECK(!wii_isfs_path("/tmp/a", host, sizeof host));                         /* before init */
    CHECK(wii_isfs_init(ROOT, 0x00010000u, 0x534D4E45u));
    CHECK(host_exists(T "/data") && host_exists("/tmp") && !host_exists("/tmp/old") && !host_exists("/tmp/y"));   /* /tmp emptied */
    CHECK(wii_isfs_path(T "/data/wiimj2d.sav", host, sizeof host) && !strcmp(host, ROOT T "/data/wiimj2d.sav"));
    CHECK(wii_isfs_path("/tmp/sys", host, sizeof host));
    CHECK(wii_isfs_path(T, host, sizeof host));
    CHECK(!wii_isfs_path("/title/00010000/534d4e46/data/x", host, sizeof host));  /* another title */
    CHECK(!wii_isfs_path("/title/00010000/534d4e45x", host, sizeof host));       /* prefix, not a directory */
    CHECK(!wii_isfs_path("/shared2/sys/SYSCONF", host, sizeof host));
    CHECK(!wii_isfs_path("/tmp/../title", host, sizeof host));
    CHECK(!wii_isfs_path("/tmp/./a", host, sizeof host));
    CHECK(!wii_isfs_path("/tmp//a", host, sizeof host));
    CHECK(!wii_isfs_path("/tmp/a/", host, sizeof host));
    CHECK(!wii_isfs_path("/tmp/a b", host, sizeof host));
    CHECK(!wii_isfs_path("tmp/a", host, sizeof host));
    CHECK(!wii_isfs_path("/tmp/01234567890123456789012345678901234567890123456789012345678", host, sizeof host));  /* 64 chars */
    CHECK(wii_isfs_path("/tmp/0123456789012345678901234567890123456789012345678901234567", host, sizeof host));   /* 63 */
    CHECK(wii_isfs_usage("/meta", 0, &b, &in) == WII_ISFS_EINVAL && wii_isfs_usage("/meta", 1, &b, &in) == WII_ISFS_ENOENT);
    at.owner_perm = 3; at.group_perm = 1; at.other_perm = 0; at.attr = 0x20;
    CHECK(wii_isfs_create("/tmp/a", 0, &at) == 0);
    f = fopen(ROOT "/tmp/a", "wb"); for (k = 0; k < 0x4001; k++) fputc(k, f); fclose(f);   /* 2 blocks */
    CHECK(wii_isfs_usage("/tmp", 0, &b, &in) == 0 && b == 2 && in == 2);
    f = fopen(ROOT "/tmp/a", "rb");
    CHECK(wii_isfs_seek(f, 0, 2) == 0x4001 && wii_isfs_seek(f, 1, 2) == WII_ISFS_EINVAL && ftell(f) == 0x4001);
    CHECK(wii_isfs_seek(f, -1, 1) == 0x4000 && wii_isfs_seek(f, -1, 0) == WII_ISFS_EINVAL && wii_isfs_seek(f, 5, 3) == WII_ISFS_EINVAL);
    fclose(f);
    CHECK(wii_isfs_init(ROOT, 0x00010000u, 0x534D4E45u));                         /* reboot: /tmp emptied, record dropped */
    CHECK(!host_exists("/tmp/a"));
    CHECK(wii_isfs_create(T "/data/keep", 0, &at) == 0);
    CHECK(wii_isfs_init(ROOT, 0x00010000u, 0x534D4E45u));                         /* records outside /tmp persist */
    CHECK(wii_isfs_get_attr(T "/data/keep", &at) == 0 && at.owner_perm == 3 && at.group_perm == 1 && at.attr == 0x20);
    CHECK(wii_isfs_delete(T "/data/keep") == 0 && wii_isfs_get_attr(T "/data/keep", &at) == WII_ISFS_ENOENT);

    /* ---- /dev/fs through the IOS layer ---- */
    put(0x80001000u, "/dev/fs");
    CHECK(call(WII_IOS_OPEN, 0x80001000u, 0, 0, 0, 0, 0));
    fs = r.r3;
    /* ReadDir count: missing -106 (game: NAND -12 NOEXISTS = no save yet), file -101 (= "is a file"), dir = entries */
    CHECK(readdir_count(fs, T "/data/wiimj2d.sav", &n) == WII_ISFS_ENOENT && n == 0xAAAAAAAAu);
    CHECK(!strcmp(logl, "/dev/fs ioctlv 4 " T "/data/wiimj2d.sav -> -106"));
    CHECK(readdir_count(fs, T "/data", &n) == 0 && n == 0);
    /* GetUsage: served path, NANDCheck table path that exists / does not, anything else stops */
    CHECK(usage(fs, T "/data", &b, &in) == 0 && b == 0 && in == 1);
    CHECK(usage(fs, "/title/00010000", &b, &in) == 0 && b == 0 && in == 3);       /* 00010000 itself, 534d4e45, data */
    CHECK(usage(fs, "/meta", &b, &in) == WII_ISFS_ENOENT);
    CHECK(usage(fs, "/shared2/title", &b, &in) == WII_ISFS_ENOENT);
    k = fatals;
    CHECK(usage(fs, "/shared2/sys", &b, &in) == 999 && fatals == k + 1 && strstr(last, "not implemented"));
    CHECK(usage(fs, "/title", &b, &in) == 999);
    /* CreateFile: ok, exists -105, parent missing -106; attributes stored from the block */
    CHECK(create(fs, 0, T "/data/wiimj2d.sav", 3, 3, 0, 0) == 0 && host_size(T "/data/wiimj2d.sav") == 0);
    CHECK(create(fs, 0, T "/data/wiimj2d.sav", 3, 3, 0, 0) == WII_ISFS_EEXIST);
    CHECK(create(fs, 0, T "/data/nodir/x", 3, 3, 0, 0) == WII_ISFS_ENOENT);
    CHECK(readdir_count(fs, T "/data/wiimj2d.sav", &n) == WII_ISFS_EINVAL);
    CHECK(readdir_count(fs, T "/data", &n) == 0 && n == 1);
    k = fatals;
    CHECK(create(fs, 0, "/shared2/x", 3, 3, 0, 0) == 999 && fatals == k + 1);
    /* CreateDir */
    CHECK(create(fs, 1, "/tmp/sys", 3, 3, 3, 0) == 0 && create(fs, 1, "/tmp/sys", 3, 3, 3, 0) == WII_ISFS_EEXIST);
    /* GetAttr: owner/group 0, path, perms, attr; missing -106; existing without record stops */
    CHECK(getattr(fs, T "/data/wiimj2d.sav") == 0 && wii_load_u32(OUT) == 0 && wii_load_u16(OUT + 4) == 0);
    CHECK(wii_load_u8(OUT + 70) == 3 && wii_load_u8(OUT + 71) == 3 && wii_load_u8(OUT + 72) == 0 && wii_load_u8(OUT + 73) == 0);
    CHECK(wii_load_u8(OUT + 6) == '/' && wii_load_u8(OUT + 75) == 0);
    CHECK(getattr(fs, T "/data/none") == WII_ISFS_ENOENT);
    f = fopen(ROOT T "/data/foreign", "wb"); fclose(f);
    k = fatals;
    CHECK(getattr(fs, T "/data/foreign") == 999 && fatals == k + 1 && strstr(last, "no attributes"));
    remove(ROOT T "/data/foreign");
    /* Open: missing -106 (no fd), mode 0 and directories stop */
    CHECK(open_(T "/data/none", 1) == WII_ISFS_ENOENT);
    k = fatals;
    CHECK(open_(T "/data/wiimj2d.sav", 0) == 999 && fatals == k + 1 && strstr(last, "not modelled"));
    CHECK(open_(T "/data", 1) == 999 && fatals == k + 2);
    CHECK(open_("/shared2/sys/other", 1) == 999 && strstr(last, "path not implemented"));
    /* the NANDSafeOpen sequence seen in the game: read the (empty) original, write the temp copy, rename it over */
    fd = open_(T "/data/wiimj2d.sav", 1);
    CHECK(fd == 1 && !strcmp(logl, "open " T "/data/wiimj2d.sav mode 1 -> 1"));      /* fd 0 is /dev/fs */
    CHECK(create(fs, 0, "/tmp/sys/wiimj2d.sav", 3, 3, 0, 0) == 0);
    fd2 = open_("/tmp/sys/wiimj2d.sav", 2);
    CHECK(fd2 > fd);
    CHECK(call(WII_IOS_READ, fd, DATA, 0x4000, 0, 0, 0) && r.r3 == 0);
    CHECK(call(WII_IOS_SEEK, fd2, 0, 0, 0, 0, 0) && r.r3 == 0);
    for (k = 0; k < 0x3FA0; k++) wii_store_u8(DATA + k, (uint8_t)(k * 7));
    CHECK(call(WII_IOS_WRITE, fd2, DATA, 0x3FA0, 0, 0, 0) && r.r3 == 0x3FA0);
    CHECK(!strcmp(logl, "write /tmp/sys/wiimj2d.sav 0x3FA0 -> 16288"));
    CHECK(host_size("/tmp/sys/wiimj2d.sav") == 0x3FA0);
    k = fatals;
    CHECK(!call(WII_IOS_READ, fd2, DATA, 4, 0, 0, 0) && fatals == k + 1 && strstr(last, "mode 2"));   /* write-only fd */
    CHECK(!call(WII_IOS_WRITE, fd, DATA, 4, 0, 0, 0) && fatals == k + 2 && strstr(last, "mode 1"));   /* read-only fd */
    CHECK(call(WII_IOS_SEEK, fd2, 1, 2, 0, 0, 0) && (int32_t)r.r3 == WII_ISFS_EINVAL);                 /* past the end */
    CHECK(call(WII_IOS_SEEK, fd2, -16, 2, 0, 0, 0) && r.r3 == 0x3F90);
    CHECK(call(WII_IOS_CLOSE, fd2, 0, 0, 0, 0, 0) && r.r3 == 0 && !wii_ios_fd_path(fd2));
    CHECK(call(WII_IOS_CLOSE, fd, 0, 0, 0, 0, 0) && r.r3 == 0);
    CHECK(ren(fs, "/tmp/sys/wiimj2d.sav", T "/data/wiimj2d.sav") == 0);              /* replaces the existing file */
    CHECK(!host_exists("/tmp/sys/wiimj2d.sav") && host_size(T "/data/wiimj2d.sav") == 0x3FA0);
    CHECK(!strcmp(logl, "/dev/fs ioctl 8 /tmp/sys/wiimj2d.sav -> " T "/data/wiimj2d.sav -> 0"));
    CHECK(getattr(fs, T "/data/wiimj2d.sav") == 0 && wii_load_u8(OUT + 71) == 3);
    /* read it back (mode 3) */
    fd = open_(T "/data/wiimj2d.sav", 3);
    CHECK(fd >= 0 && call(WII_IOS_SEEK, fd, 0x10, 0, 0, 0, 0) && r.r3 == 0x10);
    CHECK(call(WII_IOS_READ, fd, DATA + 0x8000, 4, 0, 0, 0) && r.r3 == 4 && wii_load_u8(DATA + 0x8000) == (uint8_t)(0x10 * 7));
    CHECK(call(WII_IOS_WRITE, fd, DATA, 2, 0, 0, 0) && r.r3 == 2 && host_size(T "/data/wiimj2d.sav") == 0x3FA0);   /* no truncation */
    /* GetFileStats on the file fd (NANDGetLength): {length, position}, position unchanged */
    wii_store_u32(OUT, 0); wii_store_u32(OUT + 4, 0);
    CHECK(call(WII_IOS_IOCTL, fd, 11, 0, 0, OUT, 8) && r.r3 == 0 && wii_load_u32(OUT) == 0x3FA0 && wii_load_u32(OUT + 4) == 0x16);
    CHECK(call(WII_IOS_READ, fd, DATA + 0x8000, 1, 0, 0, 0) && wii_load_u8(DATA + 0x8000) == (uint8_t)(0x16 * 7));
    k = fatals;
    CHECK(!call(WII_IOS_IOCTL, fs, 11, 0, 0, OUT, 8) && fatals == k + 1);          /* on /dev/fs itself: not implemented */
    CHECK(!call(WII_IOS_IOCTL, fd, 12, 0, 0, OUT, 8) && fatals == k + 2);          /* other ioctl on a file fd */
    CHECK(call(WII_IOS_CLOSE, fd, 0, 0, 0, 0, 0));
    /* Rename: missing source -106, directory stops */
    CHECK(ren(fs, "/tmp/sys/none", T "/data/x") == WII_ISFS_ENOENT);
    k = fatals;
    CHECK(ren(fs, "/tmp/sys", "/tmp/sys2") == 999 && fatals == k + 1 && strstr(last, "directory rename"));
    /* Delete: file, empty dir, missing -106, non-empty dir stops */
    CHECK(create(fs, 0, "/tmp/sys/t", 3, 3, 0, 0) == 0);
    k = fatals;
    CHECK(del(fs, "/tmp/sys") == 999 && fatals == k + 1 && strstr(last, "non-empty"));
    CHECK(del(fs, "/tmp/sys/t") == 0 && del(fs, "/tmp/sys") == 0 && !host_exists("/tmp/sys"));
    CHECK(del(fs, "/tmp/sys") == WII_ISFS_ENOENT);
    /* usage now counts the save: 16288 bytes = 1 block */
    CHECK(usage(fs, T "/data", &b, &in) == 0 && b == 1 && in == 2);
    /* the SYSCONF path (private_nand) is not affected: still refused when absent */
    wii_ios_set_nand("build/no_nand");
    k = fatals;
    put(0x80001200u, "/shared2/sys/SYSCONF");
    CHECK(!call(WII_IOS_OPEN, 0x80001200u, 1, 0, 0, 0, 0) && fatals == k + 1);
    wii_ios_reset();

    /* replacing a file leaves nothing else behind; what a power cut leaves is put right at the next start */
    CHECK(!host_exists("/isfs_attrs.txt.tmp") && !host_exists("/isfs_attrs.txt.old") && !host_exists(T "/data/wiimj2d.sav.old"));
    host_put(T "/data/a.sav.old", "before"); host_put("/tmp/x", "half");                 /* cut before the new file took its place */
    host_put(T "/data/b.sav.old", "before"); host_put(T "/data/b.sav", "new");           /* cut before the old file went */
    host_put("/isfs_attrs.txt.old", "/title/00010000/534d4e45/data/a.sav 3 2 1 0\n");
    { char p[300]; snprintf(p, sizeof p, ROOT "/isfs_attrs.txt"); remove(p); }
    CHECK(wii_isfs_init(ROOT, 0x00010000, 0x534d4e45));
    CHECK(host_is(T "/data/a.sav", "before") && !host_exists(T "/data/a.sav.old"));
    CHECK(host_is(T "/data/b.sav", "new") && !host_exists(T "/data/b.sav.old"));
    { WiiIsfsAttr at; CHECK(wii_isfs_get_attr(T "/data/a.sav", &at) == 0 && at.owner_perm == 3 && at.group_perm == 2 && at.other_perm == 1); }
    CHECK(!host_exists("/tmp/x") && !host_exists("/isfs_attrs.txt.old"));
    /* the file in the way cannot step aside (a folder with that name): the old file stays whole, the call fails */
    if (wii_isfs_test_fat) {
        char p[300]; snprintf(p, sizeof p, ROOT T "/data/a.sav.old"); mkdir(p, 0755);
        host_put("/tmp/y", "newer");
        CHECK(wii_isfs_rename("/tmp/y", T "/data/a.sav") == WII_ISFS_EACCESS && host_is(T "/data/a.sav", "before") && host_is("/tmp/y", "newer"));
        rmdir(p);
        wii_isfs_test_fat = 2;                                 /* the old file has stepped aside, the new one cannot take its place */
        CHECK(wii_isfs_rename("/tmp/y", T "/data/a.sav") == WII_ISFS_EACCESS && host_is(T "/data/a.sav", "before") && !host_exists(T "/data/a.sav.old"));
        wii_isfs_test_fat = 1;
        CHECK(wii_isfs_rename("/tmp/y", T "/data/a.sav") == 0 && host_is(T "/data/a.sav", "newer") && !host_exists("/tmp/y") && !host_exists(T "/data/a.sav.old"));
    }

    printf("%s: %d checks, %d failed\n", wii_isfs_test_fat ? "renames as on the 3DS" : "POSIX renames", checks, failed);
    return failed != 0;
}
