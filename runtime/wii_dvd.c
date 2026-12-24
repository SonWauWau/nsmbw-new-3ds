/* wii_dvd.c - see wii_dvd.h. */
#define _POSIX_C_SOURCE 200809L
#include "wii_dvd.h"
#include "wii_mem.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

typedef struct DiscFile {
    uint64_t start;       /* byte offset in the data partition */
    uint64_t size;
    char*    path;        /* relative to the disc dir: "sys/boot.bin", "files/..." */
    int      checked;     /* host file seen with this exact size (always, unless wii_dvd_defer_file_checks) */
} DiscFile;
int wii_dvd_defer_file_checks;

static char      g_dir[1024];
static uint8_t   g_boot[0x440];
static uint8_t*  g_fst;
static uint32_t  g_fst_size;
static DiscFile* g_files;
static uint32_t  g_count, g_fst_files;
static char      g_err[1280];
/* The last few host files stay open (a level's music and the files loaded next to it alternate); opening one takes about 23 ms in
 * Azahar. Read with read(), in blocks of 64 KB: with 1 KB blocks loading takes 1.5 times as long (measured 2026-12-22). fread, used
 * before, already passed big reads on in one piece, so this is no gain over it. The block goes through our own buffer, never
 * straight into guest RAM: as far as I know the 3DS kernel lends whole pages to the file system for the time of a read, and the
 * game's data around the destination is used by other threads meanwhile (not tried on hardware). */
#ifndef WII_DVD_BLOCK                            /* other sizes: only to measure */
#  define WII_DVD_BLOCK (64 * 1024)
#endif
enum { OPEN_FILES = 4, BLOCK = WII_DVD_BLOCK };
static struct { int fd, index; unsigned used; } g_open[OPEN_FILES] = { {-1, -1, 0}, {-1, -1, 0}, {-1, -1, 0}, {-1, -1, 0} };
static unsigned  g_use;
static uint8_t   g_block[BLOCK] __attribute__((aligned(4096)));
static void close_files(void) { for (int k = 0; k < OPEN_FILES; k++) { if (g_open[k].fd >= 0) close(g_open[k].fd); g_open[k].fd = g_open[k].index = -1; g_open[k].used = 0; } }
static unsigned long long g_reads, g_bytes, g_opens, g_open_ticks;
uint64_t (*wii_dvd_clock)(void);
unsigned long long wii_dvd_opens(void) { return g_opens; }
unsigned long long wii_dvd_open_ticks(void) { return g_open_ticks; }
static uint64_t now(void) { return wii_dvd_clock ? wii_dvd_clock() : 0; }
void (*wii_dvd_fatal_hook)(const char* why);

static int fail(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_err, sizeof g_err, fmt, ap);
    va_end(ap);
    return 0;
}
const char* wii_dvd_error(void) { return g_err; }
uint32_t wii_dvd_file_count(void) { return g_fst_files; }
uint32_t wii_dvd_fst_size(void) { return g_fst_size; }
unsigned long long wii_dvd_reads(void) { return g_reads; }
unsigned long long wii_dvd_bytes(void) { return g_bytes; }

static uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int host_size(const char* rel, uint64_t* size)
{
    char p[2048];
    struct stat st;
    snprintf(p, sizeof p, "%s/%s", g_dir, rel);
    if (stat(p, &st) != 0 || !S_ISREG(st.st_mode)) return 0;
    *size = (uint64_t)st.st_size;
    return 1;
}

static uint8_t* read_whole(const char* rel, size_t* n)
{
    char p[2048];
    FILE* f;
    long len;
    uint8_t* b;
    snprintf(p, sizeof p, "%s/%s", g_dir, rel);
    if (!(f = fopen(p, "rb"))) return NULL;
    if (fseek(f, 0, SEEK_END) || (len = ftell(f)) < 0 || fseek(f, 0, SEEK_SET)) { fclose(f); return NULL; }
    b = (uint8_t*)malloc(len ? (size_t)len : 1);
    if (!b || fread(b, 1, (size_t)len, f) != (size_t)len) { free(b); fclose(f); return NULL; }
    fclose(f);
    *n = (size_t)len;
    return b;
}

static int add(uint64_t start, uint64_t size, const char* path)
{
    DiscFile* f = &g_files[g_count++];
    const size_t n = strlen(path) + 1;
    f->start = start;
    f->size = size;
    f->checked = 1;
    if (!(f->path = (char*)malloc(n))) return 0;
    memcpy(f->path, path, n);
    return 1;
}

void wii_dvd_close(void)
{
    uint32_t i;
    close_files();
    for (i = 0; i < g_count; i++) free(g_files[i].path);
    free(g_files); free(g_fst);
    g_files = NULL; g_fst = NULL;
    g_count = g_fst_files = g_fst_size = 0;
    g_reads = g_bytes = g_opens = g_open_ticks = 0;
}

int wii_dvd_open(const char* dir, const char* game_id)
{
    size_t n = 0;
    uint8_t* boot;
    uint32_t entries, strings, i, depth = 0;
    uint32_t dir_end[64];
    size_t dir_len[64];
    char path[1024];
    static const char* const sys_files[3] = { "sys/boot.bin", "sys/bi2.bin", "sys/apploader.img" };
    static const uint64_t sys_start[3] = { 0, 0x440, 0x2440 };

    wii_dvd_close();
    snprintf(g_dir, sizeof g_dir, "%s", dir ? dir : "");
    if (!(boot = read_whole("sys/boot.bin", &n))) return fail("%s/sys/boot.bin: cannot read", g_dir);
    if (n != sizeof g_boot) { free(boot); return fail("sys/boot.bin: %zu bytes, expected 0x440", n); }
    memcpy(g_boot, boot, n);
    free(boot);
    if (be32(g_boot + 0x18) != 0x5D1C9EA3u) return fail("sys/boot.bin: no Wii disc magic at 0x18");
    if (game_id && memcmp(g_boot, game_id, 6) != 0)
        return fail("sys/boot.bin: game ID %.6s, expected %.6s", (const char*)g_boot, game_id);
    if (!(g_fst = read_whole("sys/fst.bin", &n))) return fail("%s/sys/fst.bin: cannot read", g_dir);
    g_fst_size = (uint32_t)n;
    if ((uint64_t)be32(g_boot + 0x428) * 4 != n)
        return fail("sys/fst.bin: %zu bytes, boot.bin says %llu", n, (unsigned long long)be32(g_boot + 0x428) * 4);
    if (n < 12 || g_fst[0] != 1) return fail("sys/fst.bin: entry 0 is not the root directory");
    entries = be32(g_fst + 8);
    strings = entries * 12;
    if (entries == 0 || strings > n) return fail("sys/fst.bin: %u entries do not fit in %zu bytes", entries, n);

    g_files = (DiscFile*)calloc(entries + 5, sizeof *g_files);
    if (!g_files) return fail("out of memory");
    for (i = 0; i < 3; i++) {
        uint64_t sz;
        if (!host_size(sys_files[i], &sz)) return fail("%s/%s: missing", g_dir, sys_files[i]);
        if (!add(sys_start[i], sz, sys_files[i])) return fail("out of memory");
    }
    {
        uint64_t sz;
        if (!host_size("sys/main.dol", &sz)) return fail("%s/sys/main.dol: missing", g_dir);
        if (!add((uint64_t)be32(g_boot + 0x420) * 4, sz, "sys/main.dol")) return fail("out of memory");
        if (!add((uint64_t)be32(g_boot + 0x424) * 4, g_fst_size, "sys/fst.bin")) return fail("out of memory");
    }

    /* Walk the FST: directory entry = {1, name, parent, next index}; file = {0, name, offset/4, size}. */
    strcpy(path, "files");
    dir_end[0] = entries; dir_len[0] = strlen(path);
    for (i = 1; i < entries; i++) {
        const uint8_t* e = g_fst + 12 * i;
        const uint32_t name = be32(e) & 0xFFFFFF;
        const char* s = (const char*)g_fst + strings + name;
        size_t len;
        while (depth > 0 && i >= dir_end[depth]) depth--;
        if (strings + name >= n || !memchr(s, 0, n - strings - name))
            return fail("sys/fst.bin: entry %u name out of range", i);
        path[dir_len[depth]] = 0;
        len = strlen(path);
        if (len + 1 + strlen(s) + 1 > sizeof path) return fail("sys/fst.bin: path too long at entry %u", i);
        snprintf(path + len, sizeof path - len, "/%s", s);
        if (e[0] == 1) {
            const uint32_t next = be32(e + 8);
            if (next <= i || next > dir_end[depth] || depth + 1 >= 64)
                return fail("sys/fst.bin: directory entry %u (%s) has a bad end index %u", i, path, next);
            depth++;
            dir_end[depth] = next; dir_len[depth] = strlen(path);
        } else if (e[0] == 0 && wii_dvd_defer_file_checks) {
            if (!add((uint64_t)be32(e + 4) * 4, be32(e + 8), path)) return fail("out of memory");
            g_files[g_count - 1].checked = 0;                      /* checked at its first read */
            g_fst_files++;
        } else if (e[0] == 0) {
            uint64_t sz;
            if (!host_size(path, &sz)) return fail("%s/%s: missing (listed in the FST)", g_dir, path);
            if (sz != be32(e + 8))
                return fail("%s/%s: %llu bytes, the FST says %u", g_dir, path, (unsigned long long)sz, be32(e + 8));
            if (!add((uint64_t)be32(e + 4) * 4, sz, path)) return fail("out of memory");
            g_fst_files++;
        } else {
            return fail("sys/fst.bin: entry %u has type %u", i, e[0]);
        }
    }
    g_err[0] = 0;
    return 1;
}

uint32_t wii_dvd_install(void)
{
    const uint32_t hi = wii_load_u32(0x80000034u);
    const uint32_t addr = (hi - g_fst_size) & ~31u;
    uint8_t* p;
    if (!g_fst) { fail("no disc open"); return 0; }
    if (!hi || hi < g_fst_size || !(p = wii_translate(addr, g_fst_size))) {
        fail("FST (%u bytes) does not fit below arena hi 0x%08X", g_fst_size, hi);
        return 0;
    }
    memcpy(p, g_fst, g_fst_size);
    wii_store_u32(0x80000034u, addr);
    wii_store_u32(0x80000038u, addr);
    wii_store_u32(0x8000003Cu, (g_fst_size + 31) & ~31u);
    wii_store_u8(0x80000006u, g_boot[6]);
    wii_store_u8(0x80000007u, g_boot[7]);
    return addr;
}

static int find(uint64_t off)
{
    uint32_t i;
    for (i = 0; i < g_count; i++)
        if (off >= g_files[i].start && off - g_files[i].start < g_files[i].size) return (int)i;
    return -1;
}

const char* wii_dvd_path_at(uint64_t off)
{
    const int i = find(off);
    return i < 0 ? NULL : g_files[i].path;
}

int wii_dvd_read(uint64_t off, uint32_t addr, uint32_t len)
{
    const int i = find(off);
    DiscFile* f;
    uint64_t rel, have;
    uint8_t* dst = NULL;
    if (!g_fst) return fail("DVD read 0x%llX: no disc open", (unsigned long long)off);
    if (i < 0) return fail("DVD read 0x%llX+0x%X: offset is in no file of the disc", (unsigned long long)off, len);
    f = &g_files[i];
    rel = off - f->start;
    if (rel + len > f->size + 31)
        return fail("DVD read 0x%llX+0x%X: runs %llu bytes past the end of %s (%llu bytes)", (unsigned long long)off,
                    len, (unsigned long long)(rel + len - f->size), f->path, (unsigned long long)f->size);
    if (len && !(dst = wii_translate(addr, len)))
        return fail("DVD read of %s: destination 0x%08X+0x%X is not guest RAM", f->path, addr, len);
    have = f->size - rel < len ? f->size - rel : len;
    if (have) {
        int k = 0, n;
        uint64_t done = 0;
        for (n = 0; n < OPEN_FILES; n++) {                         /* open already, else the longest unused one */
            if (g_open[n].index == i) { k = n; break; }
            if (g_open[n].used < g_open[k].used) k = n;
        }
        if (g_open[k].index != i) {
            char p[2048];
            struct stat st;
            const uint64_t t0 = now();
            if (g_open[k].fd >= 0) close(g_open[k].fd);
            snprintf(p, sizeof p, "%s/%s", g_dir, f->path);
            g_open[k].fd = open(p, O_RDONLY);
            g_opens++; g_open_ticks += now() - t0;
            g_open[k].index = g_open[k].fd >= 0 ? i : -1;
            if (g_open[k].fd < 0) return fail(f->checked ? "%s: cannot open" : "%s: missing (listed in the FST)", p);
            if (!f->checked) {                                     /* deferred check (wii_dvd_defer_file_checks) */
                const char* why = NULL;
                if (fstat(g_open[k].fd, &st) != 0) why = "cannot get its size";
                if (why || (uint64_t)st.st_size != f->size) {
                    close(g_open[k].fd); g_open[k].fd = g_open[k].index = -1;
                    return why ? fail("%s: %s", p, why) : fail("%s: %llu bytes, the FST says %llu", p, (unsigned long long)st.st_size, (unsigned long long)f->size);
                }
                f->checked = 1;
            }
        }
        g_open[k].used = ++g_use;
        if (lseek(g_open[k].fd, (off_t)rel, SEEK_SET) != (off_t)rel) return fail("%s: cannot go to %llu", f->path, (unsigned long long)rel);
        while (done < have) {
            const size_t want = have - done < BLOCK ? (size_t)(have - done) : BLOCK;
            const ssize_t got = read(g_open[k].fd, g_block, want);
            if (got <= 0) return fail("%s: read of %llu bytes at %llu failed", f->path, (unsigned long long)have, (unsigned long long)rel);
            memcpy(dst + done, g_block, (size_t)got);
            done += (uint64_t)got;
        }
    }
    if (len > have) memset(dst + have, 0, (size_t)(len - have));
    g_reads++;
    g_bytes += len;
    return 1;
}
