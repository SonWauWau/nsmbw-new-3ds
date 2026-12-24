/* Tests the IOS HLE core against the request layout read from the game's SDK code (not Dolphin). */
#include "wii_ios.h"
#include "wii_mem.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t m1[WII_MEM1_MAP_SIZE], m2[64u << 20];
static int checks, failed, fatals;
static char last[256];
static void on_fatal(const char* why) { fatals++; snprintf(last, sizeof last, "%s", why); }
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s (last: %s)\n", __LINE__, #c, last); } } while (0)

static void put(uint32_t addr, const char* s) { do wii_store_u8(addr++, (uint8_t)*s); while (*s++); }

int main(void)
{
    WiiIosResult r;
    uint32_t a[8];
    wii_mem_init(m1, m2);
    wii_ios_fatal_hook = on_fatal;
    put(0x80001000u, "/dev/stm/immediate");
    put(0x80001100u, "/dev/stm/eventhook");
    put(0x80001200u, "/shared2/sys/SYSCONF");

    memset(a, 0, sizeof a); a[0] = 0x80001000u;
    CHECK(wii_ios_call(WII_IOS_OPEN, 0, a, &r) && r.r3 == 0 && !r.callback);
    a[0] = 0x80001100u;
    CHECK(wii_ios_call(WII_IOS_OPEN, 0, a, &r) && r.r3 == 1);
    CHECK(!strcmp(wii_ios_fd_path(1), "/dev/stm/eventhook"));

    /* OpenAsync(path, mode, cb, ud): returns 0, callback gets the fd */
    a[0] = 0x80001000u; a[2] = 0x80004000u; a[3] = 77;
    CHECK(wii_ios_call(WII_IOS_OPEN, 1, a, &r) && r.r3 == 0 && r.callback == 0x80004000u && r.cb_result == 2 && r.cb_arg == 77);

    /* the STM event hook stays pending: no callback */
    { const uint32_t e[8] = { 1, 0x1000, 0x80002000u, 32, 0x80002020u, 32, 0x80004010u, 0 };
      CHECK(wii_ios_call(WII_IOS_IOCTL, 1, e, &r) && r.r3 == 0 && !r.callback && fatals == 0);
      CHECK(!wii_ios_call(WII_IOS_IOCTL, 0, e, &r) && fatals == 1 && strstr(last, "never completes")); }
    /* same ioctl on the other device is not implemented */
    { const uint32_t e[8] = { 0, 0x1000, 0, 0, 0, 0, 0, 0 };
      CHECK(!wii_ios_call(WII_IOS_IOCTL, 0, e, &r) && fatals == 2 && strstr(last, "/dev/stm/immediate") && strstr(last, "0x1000")); }

    /* CloseAsync(fd, cb, ud), then the fd is dead and reusable */
    { const uint32_t e[8] = { 2, 0x80004020u, 5 };
      CHECK(wii_ios_call(WII_IOS_CLOSE, 1, e, &r) && r.callback == 0x80004020u && r.cb_result == 0 && r.cb_arg == 5);
      CHECK(!wii_ios_fd_path(2));
      CHECK(wii_ios_call(WII_IOS_CLOSE, 0, e, &r) && r.r3 == (uint32_t)WII_IOS_EINVAL); }
    { const uint32_t e[8] = { 0xFFFFFFFFu };
      CHECK(wii_ios_call(WII_IOS_CLOSE, 0, e, &r) && r.r3 == (uint32_t)WII_IOS_EINVAL); }

    /* callback/userdata position for each async command */
    { const int cmd[] = { WII_IOS_READ, WII_IOS_WRITE, WII_IOS_SEEK, WII_IOS_IOCTL, WII_IOS_IOCTLV };
      const int pos[] = { 3, 3, 3, 6, 5 };
      uint32_t e[8]; int i, k;
      for (k = 0; k < 5; k++) {
          for (i = 0; i < 8; i++) e[i] = 100 + i;
          e[0] = 9;   /* not open: completes with EINVAL */
          CHECK(wii_ios_call(cmd[k], 1, e, &r) && r.callback == 100u + pos[k] && r.cb_arg == 101u + pos[k] && r.cb_result == (uint32_t)WII_IOS_EINVAL);
      } }

    /* unknown paths are never faked */
    memset(a, 0, sizeof a); a[0] = 0x80001200u;
    CHECK(!wii_ios_call(WII_IOS_OPEN, 0, a, &r) && fatals == 3 && strstr(last, "SYSCONF"));
    wii_ios_reset();
    CHECK(!wii_ios_fd_path(0));

    /* ES title id + data dir */
    {
        uint32_t e[8] = { 0x80001300u };
        char got[30];
        int i;
        put(0x80001300u, "/dev/es");
        CHECK(wii_ios_call(WII_IOS_OPEN, 0, e, &r) && r.r3 == 0);
        wii_store_u32(0x80000000u, 0x534D4E45u);                  /* "SMNE" */
        wii_store_u32(0x80005000u, 0x80005100u); wii_store_u32(0x80005004u, 8);
        e[0] = 0; e[1] = 0x20; e[2] = 0; e[3] = 1; e[4] = 0x80005000u;
        CHECK(wii_ios_call(WII_IOS_IOCTLV, 0, e, &r) && r.r3 == 0 && wii_load_u32(0x80005100u) == 0x00010000u && wii_load_u32(0x80005104u) == 0x534D4E45u);
        wii_store_u32(0x80005000u, 0x80005100u); wii_store_u32(0x80005004u, 8);
        wii_store_u32(0x80005008u, 0x80005200u); wii_store_u32(0x8000500Cu, 30);
        e[1] = 0x1D; e[2] = 1;
        CHECK(wii_ios_call(WII_IOS_IOCTLV, 0, e, &r) && r.r3 == 0);
        for (i = 0; i < 30; i++) got[i] = (char)wii_load_u8(0x80005200u + i);
        CHECK(!strcmp(got, "/title/00010000/534d4e45/data"));
        wii_store_u32(0x80005008u, 0x80005300u); wii_store_u32(0x8000500Cu, 216);
        wii_store_u8(0x80005300u + 215, 7); wii_store_u8(0x80005300u + 216, 7);
        e[1] = 0x1B;
        CHECK(wii_ios_call(WII_IOS_IOCTLV, 0, e, &r) && !wii_load_u8(0x80005300u + 215) && wii_load_u8(0x80005300u + 216) == 7);
        wii_store_u32(0x80005010u, 0x80005400u); wii_store_u32(0x80005014u, 4); wii_store_u32(0x80005400u, 9);
        e[1] = 0x16; e[3] = 2;
        CHECK(wii_ios_call(WII_IOS_IOCTLV, 0, e, &r) && wii_load_u32(0x80005400u) == 0);
        e[3] = 1;
        e[1] = 0x99;
        CHECK(!wii_ios_call(WII_IOS_IOCTLV, 0, e, &r));
        wii_ios_reset();
    }

    /* NAND file: read-only open, read, seek, end of file (synthetic file) */
    {
        uint32_t e[8] = { 0x80001200u, 1 };
        FILE* f;
        if (system("rm -rf build/t_nand && mkdir -p build/t_nand/shared2/sys")) return 1;
        f = fopen("build/t_nand/shared2/sys/SYSCONF", "wb"); fputs("SCv0abcd", f); fclose(f);
        wii_ios_set_nand("build/t_nand");
        CHECK(wii_ios_call(WII_IOS_OPEN, 0, e, &r) && r.r3 == 0);
        e[0] = 0; e[1] = 0x80003000u; e[2] = 4;
        CHECK(wii_ios_call(WII_IOS_READ, 0, e, &r) && r.r3 == 4 && wii_load_u32(0x80003000u) == 0x53437630u);
        e[1] = 0; e[2] = 2;
        CHECK(wii_ios_call(WII_IOS_SEEK, 0, e, &r) && r.r3 == 8);
        e[1] = 6; e[2] = 0;
        CHECK(wii_ios_call(WII_IOS_SEEK, 0, e, &r) && r.r3 == 6);
        e[1] = 0x80003000u; e[2] = 100;
        CHECK(wii_ios_call(WII_IOS_READ, 0, e, &r) && r.r3 == 2);
        CHECK(!wii_ios_call(WII_IOS_WRITE, 0, e, &r));
        e[0] = 0x80001200u; e[1] = 2;
        CHECK(!wii_ios_call(WII_IOS_OPEN, 0, e, &r) && strstr(last, "mode 2"));
        wii_ios_reset();
    }

    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
