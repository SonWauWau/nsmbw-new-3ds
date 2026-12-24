/* Tests the disc HLE (wii_dvd.c) on a synthetic disc written here: FST walk (nested directories, a
 * directory closing before a root file), the disc map, reads incl. the 31-byte tail rule, FST install
 * into the boot globals, and every refusal. Compares against the layout described in wii_dvd.h
 * (boot.bin / FST format as read from the SDK's DVDFastOpen + DVDInit code), not against a Wii. */
#include "wii_dvd.h"
#include "wii_mem.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static uint8_t m1[WII_MEM1_MAP_SIZE], m2[64u << 20];
static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s (err: %s)\n", __LINE__, #c, wii_dvd_error()); } } while (0)

static const char* D = "build/t_disc";
static void put32(uint8_t* p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = (uint8_t)v; }
static void wfile(const char* rel, const uint8_t* b, size_t n)
{
    char p[512];
    FILE* f;
    snprintf(p, sizeof p, "%s/%s", D, rel);
    f = fopen(p, "wb");
    if (!f || fwrite(b, 1, n, f) != n) { printf("cannot write %s\n", p); exit(1); }
    fclose(f);
}
static void pattern(uint8_t* b, size_t n, uint8_t seed) { size_t i; for (i = 0; i < n; i++) b[i] = (uint8_t)(seed + i * 7); }

/* FST: 0 root, 1 a.bin, 2 dir/, 3 dir/sub/, 4 dir/sub/c.bin, 5 dir/b.bin, 6 z.bin */
enum { N = 7 };
static uint8_t fst[N * 12 + 64];
static size_t fst_n;
static void make_fst(uint32_t c_size)
{
    static const char* names[N] = { "", "a.bin", "dir", "sub", "c.bin", "b.bin", "z.bin" };
    static const uint8_t type[N] = { 1, 0, 1, 1, 0, 0, 0 };
    const uint32_t w1[N] = { 0, 0x10000 / 4, 0, 2, 0x30000 / 4, 0x20000 / 4, 0x40000 / 4 };
    const uint32_t w2[N] = { N, 100, 6, 5, c_size, 64, 40 };
    size_t s = N * 12, i;
    memset(fst, 0, sizeof fst);
    for (i = 0; i < N; i++) {
        put32(fst + 12 * i, (uint32_t)(type[i] << 24 | (s - N * 12)));
        put32(fst + 12 * i + 4, w1[i]);
        put32(fst + 12 * i + 8, w2[i]);
        strcpy((char*)fst + s, names[i]);
        s += strlen(names[i]) + 1;
    }
    fst_n = (s + 3) & ~(size_t)3;
    wfile("sys/fst.bin", fst, fst_n);
}
static uint8_t boot[0x440];
static void make_boot(const char* id, size_t fst_bytes)
{
    memset(boot, 0, sizeof boot);
    memcpy(boot, id, 6);
    boot[7] = 1;                                  /* disc version */
    put32(boot + 0x18, 0x5D1C9EA3u);
    put32(boot + 0x420, 0x8000 / 4);              /* main.dol */
    put32(boot + 0x424, 0x9000 / 4);              /* fst.bin */
    put32(boot + 0x428, (uint32_t)fst_bytes / 4);
    put32(boot + 0x42C, (uint32_t)fst_bytes / 4);
    wfile("sys/boot.bin", boot, sizeof boot);
}

int main(void)
{
    uint8_t a[100], b[64], c[48], z[40], bi2[0x2000], app[0x100], dol[0x200], *g;
    wii_mem_init(m1, m2);
    mkdir("build", 0755); mkdir(D, 0755);
    { char p[256]; snprintf(p, sizeof p, "%s/sys", D); mkdir(p, 0755); snprintf(p, sizeof p, "%s/files", D); mkdir(p, 0755);
      snprintf(p, sizeof p, "%s/files/dir", D); mkdir(p, 0755); snprintf(p, sizeof p, "%s/files/dir/sub", D); mkdir(p, 0755); }
    pattern(a, sizeof a, 1); pattern(b, sizeof b, 2); pattern(c, sizeof c, 3); pattern(z, sizeof z, 4);
    pattern(bi2, sizeof bi2, 5); pattern(app, sizeof app, 6); pattern(dol, sizeof dol, 7);
    wfile("files/a.bin", a, sizeof a); wfile("files/dir/b.bin", b, sizeof b);
    wfile("files/dir/sub/c.bin", c, sizeof c); wfile("files/z.bin", z, sizeof z);
    wfile("sys/bi2.bin", bi2, sizeof bi2); wfile("sys/apploader.img", app, sizeof app); wfile("sys/main.dol", dol, sizeof dol);
    make_fst(sizeof c);
    make_boot("SMNE01", fst_n);

    /* open + FST walk */
    CHECK(wii_dvd_open(D, "SMNE01"));
    CHECK(wii_dvd_file_count() == 4);
    CHECK(wii_dvd_fst_size() == fst_n);
    CHECK(wii_dvd_path_at(0x10000) && !strcmp(wii_dvd_path_at(0x10000), "files/a.bin"));
    CHECK(wii_dvd_path_at(0x30000 + 47) && !strcmp(wii_dvd_path_at(0x30000 + 47), "files/dir/sub/c.bin"));
    CHECK(wii_dvd_path_at(0x20000) && !strcmp(wii_dvd_path_at(0x20000), "files/dir/b.bin"));   /* after sub/ closed */
    CHECK(wii_dvd_path_at(0x40000) && !strcmp(wii_dvd_path_at(0x40000), "files/z.bin"));       /* after dir/ closed */
    CHECK(wii_dvd_path_at(0) && !strcmp(wii_dvd_path_at(0), "sys/boot.bin"));
    CHECK(wii_dvd_path_at(0x440) && !strcmp(wii_dvd_path_at(0x440), "sys/bi2.bin"));
    CHECK(wii_dvd_path_at(0x2440) && !strcmp(wii_dvd_path_at(0x2440), "sys/apploader.img"));
    CHECK(wii_dvd_path_at(0x8000) && !strcmp(wii_dvd_path_at(0x8000), "sys/main.dol"));
    CHECK(wii_dvd_path_at(0x9000) && !strcmp(wii_dvd_path_at(0x9000), "sys/fst.bin"));
    CHECK(wii_dvd_path_at(0x10000 + 100) == NULL);                                             /* gap after a.bin */

    /* install: below BootInfo arena hi, 32-aligned, boot globals */
    wii_store_u32(0x80000034u, 0x817FEC60u);
    { const uint32_t at = wii_dvd_install();
      CHECK(at == ((0x817FEC60u - (uint32_t)fst_n) & ~31u));
      CHECK(wii_load_u32(0x80000034u) == at && wii_load_u32(0x80000038u) == at);
      CHECK(wii_load_u32(0x8000003Cu) == ((fst_n + 31) & ~31u));
      CHECK(wii_load_u8(0x80000007u) == 1 && wii_load_u8(0x80000006u) == 0);
      g = wii_translate(at, (uint32_t)fst_n);
      CHECK(g && !memcmp(g, fst, fst_n)); }

    /* reads */
    g = wii_translate(0x80100000u, 0x200);
    memset(g, 0xAA, 0x200);
    CHECK(wii_dvd_read(0x10000, 0x80100000u, 100) && !memcmp(g, a, 100) && g[100] == 0xAA);
    memset(g, 0xAA, 0x200);
    CHECK(wii_dvd_read(0x10000 + 20, 0x80100000u, 16) && !memcmp(g, a + 20, 16) && g[16] == 0xAA);
    memset(g, 0xAA, 0x200);                                     /* 31 bytes past the end: zeros */
    CHECK(wii_dvd_read(0x10000 + 64, 0x80100000u, 67) && !memcmp(g, a + 64, 36) && g[36] == 0 && g[66] == 0 && g[67] == 0xAA);
    CHECK(!wii_dvd_read(0x10000 + 64, 0x80100000u, 68) && strstr(wii_dvd_error(), "past the end of files/a.bin"));
    CHECK(!wii_dvd_read(0x10000 + 100, 0x80100000u, 4) && strstr(wii_dvd_error(), "in no file"));
    memset(g, 0xAA, 0x200);                                     /* switching host files, MEM2 destination */
    { uint8_t* h = wii_translate(0x90000000u, 64);
      CHECK(wii_dvd_read(0x30000, 0x90000000u, 48) && !memcmp(h, c, 48));
      CHECK(wii_dvd_read(0x20000, 0x90000000u, 64) && !memcmp(h, b, 64));
      CHECK(wii_dvd_read(0x40000, 0x90000000u, 40) && !memcmp(h, z, 40));
      CHECK(wii_dvd_read(0x8000 + 0x100, 0x90000000u, 32) && !memcmp(h, dol + 0x100, 32));
      CHECK(wii_dvd_read(0x9000, 0x90000000u, 32) && !memcmp(h, fst, 32));
      CHECK(wii_dvd_read(0, 0x90000000u, 8) && !memcmp(h, "SMNE01", 6)); }
    CHECK(!wii_dvd_read(0x10000, 0xCC000000u, 32) && strstr(wii_dvd_error(), "not guest RAM"));
    CHECK(wii_dvd_reads() == 9 && wii_dvd_bytes() == 100 + 16 + 67 + 48 + 64 + 40 + 32 + 32 + 8);

    /* refusals: each leaves no disc open */
    CHECK(!wii_dvd_open(D, "SMNP01") && strstr(wii_dvd_error(), "game ID SMNE01"));
    CHECK(!wii_dvd_read(0x10000, 0x80100000u, 4) && strstr(wii_dvd_error(), "no disc open"));
    make_fst(sizeof c + 4);                                     /* FST size of c.bin differs from the host file */
    CHECK(!wii_dvd_open(D, "SMNE01") && strstr(wii_dvd_error(), "files/dir/sub/c.bin: 48 bytes, the FST says 52"));
    make_fst(sizeof c);
    make_boot("SMNE01", fst_n + 4);                              /* boot.bin disagrees with fst.bin */
    CHECK(!wii_dvd_open(D, "SMNE01") && strstr(wii_dvd_error(), "boot.bin says"));
    make_boot("SMNE01", fst_n);
    { char p[256]; snprintf(p, sizeof p, "%s/files/z.bin", D); remove(p); }
    CHECK(!wii_dvd_open(D, "SMNE01") && strstr(wii_dvd_error(), "files/z.bin: missing"));
    wfile("files/z.bin", z, sizeof z);
    CHECK(wii_dvd_open(D, NULL));
    CHECK(!wii_dvd_open("build/no_such_disc", NULL) && strstr(wii_dvd_error(), "boot.bin: cannot read"));
    wii_dvd_close();

    /* deferred file checks (3DS): open does not look at FST files; each is checked at its first read */
    wii_dvd_defer_file_checks = 1;
    { char p[256]; snprintf(p, sizeof p, "%s/files/z.bin", D); remove(p); }
    make_fst(sizeof c + 4);                                     /* c.bin: FST says 52, host file has 48 */
    CHECK(wii_dvd_open(D, "SMNE01") && wii_dvd_file_count() == 4);   /* missing z.bin + wrong c.bin: open still ok */
    { uint8_t* h = m1 + 0x100000;
      CHECK(wii_dvd_read(0x10000, 0x80100000u, 32) && !memcmp(h, a, 32));          /* good file reads fine */
      CHECK(!wii_dvd_read(0x30000, 0x80100000u, 32) && strstr(wii_dvd_error(), "files/dir/sub/c.bin: 48 bytes, the FST says 52"));
      CHECK(!wii_dvd_read(0x40000, 0x80100000u, 8) && strstr(wii_dvd_error(), "files/z.bin: missing (listed in the FST)"));
      CHECK(!wii_dvd_read(0x30000, 0x80100000u, 32) && strstr(wii_dvd_error(), "the FST says 52"));   /* stays refused */
      wfile("files/z.bin", z, sizeof z);
      CHECK(wii_dvd_read(0x40000, 0x80100000u, 40) && !memcmp(h, z, 40));          /* once it exists: read */
      CHECK(wii_dvd_read(0x10000 + 64, 0x80100000u, 36) && !memcmp(h, a + 64, 36)); /* switching files: still fine */
      CHECK(wii_dvd_read(0x40000 + 8, 0x80100000u, 32) && !memcmp(h, z + 8, 32)); }
    CHECK(wii_dvd_reads() == 4);
    make_fst(sizeof c);
    CHECK(wii_dvd_open(D, "SMNE01") && wii_dvd_read(0x30000, 0x80100000u, 48) && !memcmp(m1 + 0x100000, c, 48));
    wii_dvd_defer_file_checks = 0;
    wii_dvd_close();

    /* big files: the 64 KB blocks, every edge around them; more files than stay open, in random order */
    {
        enum { NF = 7 };
        static uint8_t big[NF][300000], f2[4096];
        uint32_t len[NF], rs = 99, n2 = 0, bad = 0;
        size_t s = (NF + 1) * 12;
        memset(f2, 0, sizeof f2);
        put32(f2, 1u << 24); put32(f2 + 8, NF + 1); f2[s++] = 0;
        for (int i = 0; i < NF; i++) {
            char nm[24], rel[32];
            len[i] = i == 0 ? 65536 : i == 1 ? 65537 : i == 2 ? 131072 : (uint32_t)(150000 + 20001 * i);
            for (uint32_t k = 0; k < len[i]; k++) big[i][k] = (uint8_t)((k * 2654435761u >> 21) + (uint32_t)i * 31);
            snprintf(nm, sizeof nm, "big%d.bin", i); snprintf(rel, sizeof rel, "files/%s", nm); wfile(rel, big[i], len[i]);
            put32(f2 + 12 * (i + 1), (uint32_t)(s - (NF + 1) * 12)); put32(f2 + 12 * (i + 1) + 4, (0x100000u * (uint32_t)(i + 1)) / 4); put32(f2 + 12 * (i + 1) + 8, len[i]);
            strcpy((char*)f2 + s, nm); s += strlen(nm) + 1;
        }
        s = (s + 3) & ~(size_t)3;
        wfile("sys/fst.bin", f2, s); make_boot("SMNE01", s);
        for (int defer = 0; defer < 2; defer++) {
            wii_dvd_defer_file_checks = defer;
            CHECK(wii_dvd_open(D, "SMNE01") && wii_dvd_file_count() == NF);
            for (int t = 0; t < 4000; t++) {
                rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5;
                const uint32_t i = rs % NF, a = (rs >> 4) % 4 == 0 ? 65536u - (rs >> 8) % 3 : (rs >> 8) % 4 ? (rs >> 10) % len[i] : 0, at = a < len[i] ? a : 0;
                const uint32_t room = len[i] + 31 - at, w = (rs >> 6) % 4 == 0 ? 65536u - 1 + (rs >> 12) % 3 : (rs >> 6) % 4 == 1 ? room : (rs >> 7) % (room + 1), n = w < room ? w : room;
                uint8_t* h = wii_translate(0x90000100u, n + 64);
                memset(h - 32, 0xAA, 32); memset(h + n, 0xAA, 32);
                if (!wii_dvd_read(0x100000u * (uint64_t)(i + 1) + at, 0x90000100u, n)) { bad++; continue; }
                const uint32_t real = len[i] - at < n ? len[i] - at : n;
                if (memcmp(h, big[i] + at, real)) bad++;
                for (uint32_t k = real; k < n; k++) bad += h[k] != 0;
                for (int k = 0; k < 32; k++) bad += h[k - 32] != 0xAA || h[n + (uint32_t)k] != 0xAA;
                n2++;
            }
            CHECK(bad == 0 && n2 == 4000u * (uint32_t)(defer + 1));
            /* a file that got shorter while it is open: an error, no endless loop */
            wfile("files/big3.bin", big[3], 1000);
            CHECK(!wii_dvd_read(0x400000u, 0x90000100u, 70000) && strstr(wii_dvd_error(), "files/big3.bin"));
            wfile("files/big3.bin", big[3], len[3]);
            wii_dvd_close();
        }
        wii_dvd_defer_file_checks = 0;
        for (int i = 0; i < NF; i++) { char p[64]; snprintf(p, sizeof p, "%s/files/big%d.bin", D, i); remove(p); }
    }

    printf("disc HLE: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
