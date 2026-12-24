/* wii_isfs.c - see wii_isfs.h. POSIX host (WSL) and the SD card of the 3DS (see replace_file). */
#define _POSIX_C_SOURCE 200809L
#include "wii_isfs.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_ATTRS 256

static char g_root[512];
static char g_title[40];       /* "/title/00010000/534d4e45" */
static struct { char path[64]; WiiIsfsAttr a; } g_attr[MAX_ATTRS];
static unsigned g_nattr;

const char* wii_isfs_root(void) { return g_root; }

static int mkdir_p(const char* path)
{
    char p[1024];
    size_t i;
    if (snprintf(p, sizeof p, "%s", path) >= (int)sizeof p) return 0;
    for (i = 1; p[i]; i++) {
        if (p[i] != '/') continue;
        p[i] = 0;
        if (mkdir(p, 0755) && errno != EEXIST) return 0;
        p[i] = '/';
    }
    return !mkdir(p, 0755) || errno == EEXIST;
}

/* Removes what is inside dir (never follows symbolic links). 1 = ok. */
static int empty_dir(const char* dir)
{
    DIR* d = opendir(dir);
    struct dirent* e;
    char sub[1024];
    struct stat st;
    int ok = 1;
    if (!d) return 0;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (snprintf(sub, sizeof sub, "%s/%s", dir, e->d_name) >= (int)sizeof sub || lstat(sub, &st)) { ok = 0; continue; }
        if (S_ISDIR(st.st_mode)) ok &= empty_dir(sub) && !rmdir(sub);
        else ok &= !unlink(sub);
    }
    closedir(d);
    return ok;
}

/* rename() onto a file that exists works on POSIX, on the 3DS it fails (FSUSER_RenameFile; seen on wauwau's card,
 * 2026-12-23: isfs_attrs.txt.tmp stayed behind at every start; the save file would have failed the same way).
 * There: the old file steps aside as TO.old, the new one takes its place, the old one goes. The card holds a whole file at
 * every moment; what a power cut leaves behind is put right at the next start (recover_dir). 0 = ok, like rename(). */
#define OLD ".old"
int wii_isfs_test_fat;                          /* tests: 1 = rename() fails when the target exists, as on the 3DS; 2 = and for every file from /tmp/ */
static int plain_rename(const char* from, const char* to)
{
    struct stat st;
    if (wii_isfs_test_fat && (!stat(to, &st) || (wii_isfs_test_fat == 2 && strstr(from, "/tmp/")))) { errno = EEXIST; return -1; }
    return rename(from, to);
}
static int replace_file(const char* from, const char* to)
{
    char old[720];
    struct stat st;
    if (!plain_rename(from, to)) return 0;
    if (stat(from, &st) || stat(to, &st) || !S_ISREG(st.st_mode)) return -1;
    if (snprintf(old, sizeof old, "%s" OLD, to) >= (int)sizeof old) return -1;
    unlink(old);
    if (plain_rename(to, old)) return -1;
    if (plain_rename(from, to)) { plain_rename(old, to); return -1; }          /* back to how it was */
    unlink(old);
    return 0;
}
/* After a power cut in the middle of replace_file: X.old without X becomes X again, X.old next to X goes. */
static void recover_dir(const char* dir)
{
    DIR* d = opendir(dir);
    struct dirent* e;
    char old[1024], now[1024];
    struct stat st;
    char found[8][256];
    unsigned n = 0, i;
    if (!d) return;
    while ((e = readdir(d)) && n < 8) {                      /* collect first: no renaming while the folder is read */
        const size_t len = strlen(e->d_name);
        if (len > strlen(OLD) && len < sizeof found[0] && !strcmp(e->d_name + len - strlen(OLD), OLD)) strcpy(found[n++], e->d_name);
    }
    closedir(d);
    for (i = 0; i < n; i++) {
        if (snprintf(old, sizeof old, "%s/%s", dir, found[i]) >= (int)sizeof old) continue;
        strcpy(now, old);
        now[strlen(now) - strlen(OLD)] = 0;
        if (stat(now, &st)) plain_rename(old, now); else unlink(old);
    }
}

static int under(const char* p, const char* dir)
{
    const size_t n = strlen(dir);
    return !strncmp(p, dir, n) && (p[n] == 0 || p[n] == '/');
}

/* ---- attribute records (<root>/isfs_attrs.txt: "path ownerPerm groupPerm otherPerm attr") ---- */
static int attr_find(const char* p)
{
    unsigned i;
    for (i = 0; i < g_nattr; i++) if (!strcmp(g_attr[i].path, p)) return (int)i;
    return -1;
}
static void attr_save(void)
{
    char p[600], t[610];
    FILE* f;
    unsigned i;
    snprintf(p, sizeof p, "%s/isfs_attrs.txt", g_root);
    snprintf(t, sizeof t, "%s.tmp", p);
    if (!(f = fopen(t, "w"))) return;
    for (i = 0; i < g_nattr; i++)
        fprintf(f, "%s %u %u %u %u\n", g_attr[i].path, g_attr[i].a.owner_perm, g_attr[i].a.group_perm, g_attr[i].a.other_perm, g_attr[i].a.attr);
    if (fclose(f) == 0) replace_file(t, p);
}
static void attr_set(const char* p, const WiiIsfsAttr* a)
{
    int i = attr_find(p);
    if (i < 0) {
        if (g_nattr == MAX_ATTRS) return;
        i = (int)g_nattr++;
        snprintf(g_attr[i].path, sizeof g_attr[i].path, "%s", p);
    }
    g_attr[i].a = *a;
    attr_save();
}
static void attr_drop_tree(const char* p)       /* p and everything below it */
{
    unsigned i, k = 0;
    for (i = 0; i < g_nattr; i++) if (!under(g_attr[i].path, p)) g_attr[k++] = g_attr[i];
    g_nattr = k;
}

int wii_isfs_init(const char* root, uint32_t hi, uint32_t lo)
{
    char data[700], line[200];
    FILE* f;
    g_root[0] = g_title[0] = 0;
    g_nattr = 0;
    if (!root || !*root || snprintf(g_root, sizeof g_root, "%s", root) >= (int)sizeof g_root) return 0;
    snprintf(g_title, sizeof g_title, "/title/%08x/%08x", hi, lo);
    snprintf(data, sizeof data, "%s%s/data", g_root, g_title);
    if (!mkdir_p(data)) { g_root[0] = 0; return 0; }
    recover_dir(data);                             /* the save files */
    recover_dir(g_root);                           /* isfs_attrs.txt */
    snprintf(data, sizeof data, "%s/tmp", g_root);
    if (!mkdir_p(data) || !empty_dir(data)) { g_root[0] = 0; return 0; }
    snprintf(data, sizeof data, "%s/isfs_attrs.txt", g_root);
    if ((f = fopen(data, "r"))) {
        while (fgets(line, sizeof line, f) && g_nattr < MAX_ATTRS) {
            char p[64];
            unsigned o, g, x, t;
            if (sscanf(line, "%63s %u %u %u %u", p, &o, &g, &x, &t) != 5 || p[0] != '/') continue;
            snprintf(g_attr[g_nattr].path, sizeof g_attr[g_nattr].path, "%s", p);
            g_attr[g_nattr].a.owner_perm = (uint8_t)o; g_attr[g_nattr].a.group_perm = (uint8_t)g;
            g_attr[g_nattr].a.other_perm = (uint8_t)x; g_attr[g_nattr].a.attr = (uint8_t)t;
            g_nattr++;
        }
        fclose(f);
    }
    attr_drop_tree("/tmp");                        /* /tmp was just emptied */
    attr_save();
    return 1;
}

static int map(const char* nand, char* out, unsigned n, int any_dir)
{
    const char* c;
    size_t len;
    if (!g_root[0] || !nand || nand[0] != '/') return 0;
    len = strlen(nand);
    if (len < 2 || len > 63 || nand[len - 1] == '/') return 0;
    if (!any_dir && !under(nand, g_title) && !under(nand, "/tmp")) return 0;
    for (c = nand; *c; c++) {
        const char ch = *c;
        if (ch == '/') {
            if (c[1] == '/' || (c[1] == '.' && (c[2] == '/' || !c[2] || (c[2] == '.' && (c[3] == '/' || !c[3]))))) return 0;
            continue;
        }
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-'))
            return 0;
    }
    return snprintf(out, n, "%s%s", g_root, nand) < (int)n;
}

int wii_isfs_path(const char* nand, char* out, unsigned n) { return map(nand, out, n, 0); }

static void walk(const char* host, uint32_t* blocks, uint32_t* inodes)
{
    struct stat st;
    DIR* d;
    struct dirent* e;
    char sub[1024];
    if (lstat(host, &st)) return;
    (*inodes)++;
    if (!S_ISDIR(st.st_mode)) { *blocks += (uint32_t)((st.st_size + 0x3FFF) / 0x4000); return; }
    if (!(d = opendir(host))) return;
    while ((e = readdir(d)))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && snprintf(sub, sizeof sub, "%s/%s", host, e->d_name) < (int)sizeof sub)
            walk(sub, blocks, inodes);
    closedir(d);
}

int32_t wii_isfs_usage(const char* nand, int system_ok, uint32_t* blocks, uint32_t* inodes)
{
    char host[700];
    struct stat st;
    if (!map(nand, host, sizeof host, system_ok)) return WII_ISFS_EINVAL;
    if (stat(host, &st)) return WII_ISFS_ENOENT;
    *blocks = *inodes = 0;
    walk(host, blocks, inodes);
    return 0;
}

int32_t wii_isfs_read_dir_count(const char* nand, uint32_t* count)
{
    char host[700];
    struct stat st;
    DIR* d;
    struct dirent* e;
    uint32_t k = 0;
    if (!wii_isfs_path(nand, host, sizeof host)) return WII_ISFS_EINVAL;   /* callers check first */
    if (stat(host, &st)) return WII_ISFS_ENOENT;
    if (!S_ISDIR(st.st_mode)) return WII_ISFS_EINVAL;
    if (!(d = opendir(host))) return WII_ISFS_EACCESS;
    while ((e = readdir(d))) if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) k++;
    closedir(d);
    *count = k;
    return 0;
}

static int parent_is_dir(const char* host)
{
    char p[700];
    struct stat st;
    char* slash;
    snprintf(p, sizeof p, "%s", host);
    if (!(slash = strrchr(p, '/'))) return 0;
    *slash = 0;
    return !stat(p, &st) && S_ISDIR(st.st_mode);
}

int32_t wii_isfs_create(const char* nand, int dir, const WiiIsfsAttr* attr)
{
    char host[700];
    struct stat st;
    FILE* f;
    if (!wii_isfs_path(nand, host, sizeof host)) return WII_ISFS_EINVAL;
    if (!stat(host, &st)) return WII_ISFS_EEXIST;
    if (!parent_is_dir(host)) return WII_ISFS_ENOENT;
    if (dir) { if (mkdir(host, 0755)) return WII_ISFS_EACCESS; }
    else {
        if (!(f = fopen(host, "wb"))) return WII_ISFS_EACCESS;
        fclose(f);
    }
    attr_set(nand, attr);
    return 0;
}

int32_t wii_isfs_get_attr(const char* nand, WiiIsfsAttr* attr)
{
    char host[700];
    struct stat st;
    int i;
    if (!wii_isfs_path(nand, host, sizeof host)) return WII_ISFS_EINVAL;
    if (stat(host, &st)) return WII_ISFS_ENOENT;
    if ((i = attr_find(nand)) < 0) return WII_ISFS_UNMODELLED;
    *attr = g_attr[i].a;
    return 0;
}

int32_t wii_isfs_delete(const char* nand)
{
    char host[700];
    struct stat st;
    if (!wii_isfs_path(nand, host, sizeof host)) return WII_ISFS_EINVAL;
    if (lstat(host, &st)) return WII_ISFS_ENOENT;
    if (S_ISDIR(st.st_mode)) {
        if (rmdir(host)) return errno == ENOTEMPTY || errno == EEXIST ? WII_ISFS_UNMODELLED : WII_ISFS_EACCESS;
    } else if (unlink(host)) return WII_ISFS_EACCESS;
    attr_drop_tree(nand);
    attr_save();
    return 0;
}

int32_t wii_isfs_rename(const char* from, const char* to)
{
    char hf[700], ht[700];
    struct stat st;
    int i;
    if (!wii_isfs_path(from, hf, sizeof hf) || !wii_isfs_path(to, ht, sizeof ht)) return WII_ISFS_EINVAL;
    if (lstat(hf, &st)) return WII_ISFS_ENOENT;
    if (S_ISDIR(st.st_mode)) return WII_ISFS_UNMODELLED;
    if (!lstat(ht, &st) && S_ISDIR(st.st_mode)) return WII_ISFS_UNMODELLED;
    if (!parent_is_dir(ht)) return WII_ISFS_ENOENT;
    if (replace_file(hf, ht)) return WII_ISFS_EACCESS;
    if ((i = attr_find(from)) >= 0) {
        const WiiIsfsAttr a = g_attr[i].a;
        attr_drop_tree(from);
        attr_set(to, &a);
    } else {
        attr_drop_tree(to);
        attr_save();
    }
    return 0;
}

FILE* wii_isfs_open(const char* nand, unsigned mode, int32_t* err)
{
    char host[700];
    struct stat st;
    FILE* f;
    *err = WII_ISFS_EINVAL;
    if (!wii_isfs_path(nand, host, sizeof host)) return NULL;
    if (mode < 1 || mode > 3) { *err = WII_ISFS_UNMODELLED; return NULL; }
    if (stat(host, &st)) { *err = WII_ISFS_ENOENT; return NULL; }
    if (S_ISDIR(st.st_mode)) { *err = WII_ISFS_UNMODELLED; return NULL; }
    if (!(f = fopen(host, mode == 1 ? "rb" : "r+b"))) { *err = WII_ISFS_EACCESS; return NULL; }
    *err = 0;
    return f;
}

int32_t wii_isfs_seek(FILE* f, int32_t offset, uint32_t whence)
{
    long size, base, pos;
    if (whence > 2) return WII_ISFS_EINVAL;
    base = ftell(f);
    if (fseek(f, 0, SEEK_END)) return WII_ISFS_EINVAL;
    size = ftell(f);
    pos = (whence == 0 ? 0 : whence == 1 ? base : size) + (long)offset;
    if (pos < 0 || pos > size) { fseek(f, base, SEEK_SET); return WII_ISFS_EINVAL; }
    fseek(f, pos, SEEK_SET);
    return (int32_t)pos;
}
