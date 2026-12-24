#include "wii_ios.h"
#include "wii_mem.h"
#include "wii_isfs.h"
#include <stdio.h>
#include <string.h>

void (*wii_ios_fatal_hook)(const char* why);
void (*wii_ios_log_hook)(const char* line);
static const char* g_fd[WII_IOS_MAX_FD];       /* open device per fd, NULL = free */

/* Devices that may be opened. Opening one does not mean its requests are implemented. */
static const char* const kDevices[] = { "/dev/stm/immediate", "/dev/stm/eventhook", "/dev/fs", "/dev/es", "/dev/di" };
static const char* const kFiles[] = { "/shared2/sys/SYSCONF", "/title/00000001/00000002/data/setting.txt" };
static FILE* g_file[WII_IOS_MAX_FD];            /* set when the fd is a NAND file */
static unsigned g_fs_mode[WII_IOS_MAX_FD];      /* save-folder file (wii_isfs): open mode 1/2/3, 0 = not one */
static char g_fs_name[WII_IOS_MAX_FD][65];      /* its NAND path (g_fd points here) */
static char g_nand[512];

void wii_ios_set_nand(const char* dir) { snprintf(g_nand, sizeof g_nand, "%s", dir ? dir : ""); }

static FILE* open_nand(const char* path)
{
    char host[700];
    if (!g_nand[0]) return 0;
    snprintf(host, sizeof host, "%s%s", g_nand, path);
    return fopen(host, "rb");
}

const char* wii_ios_fd_path(int fd) { return fd >= 0 && fd < WII_IOS_MAX_FD ? g_fd[fd] : 0; }

void wii_ios_reset(void)
{
    int i;
    for (i = 0; i < WII_IOS_MAX_FD; i++) if (g_file[i]) { fclose(g_file[i]); g_file[i] = 0; }
    memset(g_fd, 0, sizeof g_fd);
    memset(g_fs_mode, 0, sizeof g_fs_mode);
}

static int fatal(const char* why)
{
    if (wii_ios_fatal_hook) wii_ios_fatal_hook(why);
    return 0;
}

static void read_path(uint32_t addr, char out[65])
{
    unsigned i;
    for (i = 0; i < 64; i++) { out[i] = (char)wii_load_u8(addr + i); if (!out[i]) return; }
    out[64] = 0;
}

/* A /dev/fs path argument that wii_isfs serves (the game's title dir or /tmp), else 0 (-> not implemented). */
static int fs_path(uint32_t addr, char out[65])
{
    char host[1024];
    read_path(addr, out);                    /* 64 characters without a NUL -> strlen 64 -> refused */
    return strlen(out) < 64 && wii_isfs_path(out, host, sizeof host);
}

/* NANDCheck's system usage table (0x803437B0 in SMNE01, read from main.dol), in its order. */
static int usage_table_path(const char* p)
{
    static const char* const t[] = { "/meta", "/ticket", "/title/00010000", "/title/00010001", "/title/00010003",
                                     "/title/00010004", "/title/00010005", "/title/00010006", "/title/00010007", "/shared2/title" };
    unsigned i;
    for (i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(p, t[i])) return 1;
    return 0;
}

/* Number of arguments before (callback, userdata) in each command's Async variant. */
static const int kArgs[8] = { 0, 2, 1, 3, 3, 3, 6, 5 };

int wii_ios_call(int cmd, int async, const uint32_t a[8], WiiIosResult* out)
{
    char why[200], path[65] = "", path2[65] = "";
    int32_t result = 0;
    int pending = 0, i, log_kind = 0;    /* 1 save-folder open, 2 /dev/fs request, 3 save-folder fd */
    const char* log_dev = "";
    memset(out, 0, sizeof *out);
    if (cmd < WII_IOS_OPEN || cmd > WII_IOS_IOCTLV) return fatal("IOS: bad command number");

    if (cmd == WII_IOS_OPEN) {
        const char* name = 0;
        FILE* file = 0;
        unsigned fs_mode = 0;
        read_path(a[0], path);
        for (i = 0; i < (int)(sizeof kDevices / sizeof *kDevices); i++) if (!strcmp(path, kDevices[i])) name = kDevices[i];
        for (i = 0; i < (int)(sizeof kFiles / sizeof *kFiles); i++)
            if (!strcmp(path, kFiles[i]) && a[1] == 1 && (file = open_nand(path)) != 0) name = kFiles[i];   /* mode 1 = read */
        /* A file in the save folder (ISFS_Open 802275A0, from NANDSafeOpen 801D9960 and NANDOpen): modes 1-3.
         * A missing file is the IOS error -106 for the caller, no fd. */
        if (!name && fs_path(a[0], path)) {
            int32_t err;
            log_kind = 1;
            file = wii_isfs_open(path, a[1], &err);
            if (err == WII_ISFS_UNMODELLED) {
                snprintf(why, sizeof why, "IOS_Open%s(\"%s\", mode %u): directory or mode not modelled", async ? "Async" : "", path, a[1]);
                return fatal(why);
            }
            if (!file) { result = err; goto done; }
            name = path;
            fs_mode = a[1];
        }
        if (!name) {
            snprintf(why, sizeof why, "IOS_Open%s(\"%s\", mode %u): path not implemented", async ? "Async" : "", path, a[1]);
            return fatal(why);
        }
        for (i = 0; i < WII_IOS_MAX_FD && g_fd[i]; i++) {}
        if (i == WII_IOS_MAX_FD) { if (file) fclose(file); return fatal("IOS_Open: out of file descriptors"); }
        if (fs_mode) { snprintf(g_fs_name[i], sizeof g_fs_name[i], "%s", path); name = g_fs_name[i]; }
        g_fd[i] = name;
        g_file[i] = file;
        g_fs_mode[i] = fs_mode;
        result = i;
    } else {
        const int fd = (int32_t)a[0];
        const char* dev = wii_ios_fd_path(fd);
        if (dev) {
            log_dev = dev;
            log_kind = g_fs_mode[fd] ? 3 : !strcmp(dev, "/dev/fs") ? 2 : 0;
        }
        if (!dev) result = WII_IOS_EINVAL;
        else if (cmd == WII_IOS_CLOSE) { g_fd[fd] = 0; g_fs_mode[fd] = 0; if (g_file[fd]) { fclose(g_file[fd]); g_file[fd] = 0; } }
        /* save-folder files: reading a write-only fd / writing a read-only fd has an IOS answer nobody checked */
        else if ((cmd == WII_IOS_READ && g_fs_mode[fd] == 2) || (cmd == WII_IOS_WRITE && g_fs_mode[fd] == 1)) {
            snprintf(why, sizeof why, "IOS_%s on \"%s\" opened with mode %u: not modelled", cmd == WII_IOS_READ ? "Read" : "Write", dev, g_fs_mode[fd]);
            return fatal(why);
        }
        else if (cmd == WII_IOS_WRITE && g_fs_mode[fd]) {      /* Write(fd, buf, len) -> bytes written */
            uint32_t n;
            for (n = 0; n < a[2]; n++) if (fputc(wii_load_u8(a[1] + n), g_file[fd]) == EOF) break;
            fflush(g_file[fd]);
            result = (int32_t)n;
        }
        else if (cmd == WII_IOS_SEEK && g_fs_mode[fd]) result = wii_isfs_seek(g_file[fd], (int32_t)a[1], a[2]);
        /* GetFileStats (ISFS_GetFileStats 80227730): ioctl 11 on the file's own fd, no in, out 8 bytes {length, position}.
         * Caller seen: NANDGetLength 801D9040 (reads the length only) from the game's save load 800CF590. */
        else if (cmd == WII_IOS_IOCTL && g_fs_mode[fd] && a[1] == 11 && a[3] == 0 && a[5] == 8) {
            const long pos = ftell(g_file[fd]);
            long len;
            fseek(g_file[fd], 0, SEEK_END);
            len = ftell(g_file[fd]);
            fseek(g_file[fd], pos, SEEK_SET);
            wii_store_u32(a[4], (uint32_t)len);
            wii_store_u32(a[4] + 4, (uint32_t)pos);
        }
        else if (cmd == WII_IOS_READ && g_file[fd]) {          /* Read(fd, buf, len) -> bytes read */
            uint32_t n;
            for (n = 0; n < a[2]; n++) {
                const int c = fgetc(g_file[fd]);
                if (c == EOF) break;
                wii_store_u8(a[1] + n, (uint8_t)c);
            }
            result = (int32_t)n;
        }
        else if (cmd == WII_IOS_SEEK && g_file[fd]) {          /* Seek(fd, offset, whence) -> new position */
            const int whence = a[2] == 0 ? SEEK_SET : a[2] == 1 ? SEEK_CUR : a[2] == 2 ? SEEK_END : -1;
            result = whence < 0 || fseek(g_file[fd], (int32_t)a[1], whence) ? WII_IOS_EINVAL : (int32_t)ftell(g_file[fd]);
        }
        /* __OSInitSTM (sub_801B6820): IoctlAsync(eventhook, 0x1000). Completes only on reset/power button. */
        else if (cmd == WII_IOS_IOCTL && a[1] == 0x1000 && !strcmp(dev, "/dev/stm/eventhook")) pending = 1;
        /* ES, a[] = fd, command, #in, #out, {pointer, length} vector (virtual addresses).
         * ES_GetTitleId (sub_801D66E0): 0x20, 0 in, 1 out (8 bytes). Disc games: 00010000 + the disc's 4-letter id.
         * ES_GetDataDir (sub_801D6640): 0x1D, 1 in (title id), 1 out (30 bytes). */
        else if (cmd == WII_IOS_IOCTLV && !strcmp(dev, "/dev/es") && a[1] == 0x20 && a[2] == 0 && a[3] == 1 && wii_load_u32(a[4] + 4) == 8) {
            const uint32_t buf = wii_load_u32(a[4]);
            wii_store_u32(buf, 0x00010000u);
            wii_store_u32(buf + 4, wii_load_u32(0x80000000u));
        }
        else if (cmd == WII_IOS_IOCTLV && !strcmp(dev, "/dev/es") && a[1] == 0x1D && a[2] == 1 && a[3] == 1 && wii_load_u32(a[4] + 12) == 30) {
            const uint32_t id = wii_load_u32(a[4]), buf = wii_load_u32(a[4] + 8);
            char dir[30] = {0};
            snprintf(dir, sizeof dir, "/title/%08x/%08x/data", wii_load_u32(id), wii_load_u32(id + 4));
            for (i = 0; i < 30; i++) wii_store_u8(buf + i, (uint8_t)dir[i]);
        }
        /* ES_DIGetTicketView (sub_801D64A0, from play-time init sub_801B84C0): 0x1B, 1 in (ticket or NULL),
         * 1 out (216 bytes). All zero = no play-time limit; the other view fields are not filled in. */
        else if (cmd == WII_IOS_IOCTLV && !strcmp(dev, "/dev/es") && a[1] == 0x1B && a[2] == 1 && a[3] == 1 && wii_load_u32(a[4] + 12) == 216) {
            const uint32_t buf = wii_load_u32(a[4] + 8);
            for (i = 0; i < 216; i++) wii_store_u8(buf + i, 0);
        }
        /* ES_GetConsumption (sub_801D6780): 0x16, 1 in (title id), 2 out (entries, count). No play time used: count 0. */
        else if (cmd == WII_IOS_IOCTLV && !strcmp(dev, "/dev/es") && a[1] == 0x16 && a[2] == 1 && a[3] == 2 && wii_load_u32(a[4] + 20) == 4) {
            wii_store_u32(wii_load_u32(a[4] + 16), 0);
        }
        /* /dev/fs ReadDir, count mode (ISFS_ReadDir 80226940 with names == NULL): ioctlv 4, 1 in {path, 64},
         * 1 out {count, 4}. Caller seen: nandGetType 801DAB90 (NANDGetType 801DAE70), from the game's save check
         * 800CEE90 on .../data/wiimj2d.sav and banner.bin. Paths outside the title dir and /tmp stop the run. */
        else if (cmd == WII_IOS_IOCTLV && !strcmp(dev, "/dev/fs") && a[1] == 4 && a[2] == 1 && a[3] == 1 &&
                 wii_load_u32(a[4] + 4) == 64 && wii_load_u32(a[4] + 12) == 4 && fs_path(wii_load_u32(a[4]), path)) {
            uint32_t n = 0;
            result = wii_isfs_read_dir_count(path, &n);
            if (result == 0) wii_store_u32(wii_load_u32(a[4] + 8), n);
        }
        /* /dev/fs GetUsage (ISFS_GetUsage 80227260): ioctlv 12, 1 in {path, 64}, 2 out {blocks, 4} {inodes, 4}.
         * Caller seen: NANDCheck 801DB140 (from the game's 800CEFE0), on the home dir and, through 801DB080, on
         * each path of its table 0x803437B0 (summed; -106 counts as 0). Those table paths are answered from what
         * exists under the save folder (only ancestors of the title dir can); every other path stops. */
        else if (cmd == WII_IOS_IOCTLV && !strcmp(dev, "/dev/fs") && a[1] == 12 && a[2] == 1 && a[3] == 2 &&
                 wii_load_u32(a[4] + 4) == 64 && wii_load_u32(a[4] + 12) == 4 && wii_load_u32(a[4] + 20) == 4 &&
                 (fs_path(wii_load_u32(a[4]), path) || usage_table_path(path))) {
            uint32_t blocks = 0, inodes = 0;
            result = wii_isfs_usage(path, 1, &blocks, &inodes);
            if (result == 0) { wii_store_u32(wii_load_u32(a[4] + 8), blocks); wii_store_u32(wii_load_u32(a[4] + 16), inodes); }
        }
        /* /dev/fs CreateFile (ISFS_CreateFile 802273A0): ioctl 9, in = 76-byte block {ids +0, path +6 (64),
         * perms +70/71/72, attr +73}, no out. Caller seen: NANDCreate 801D84E0 from the game's 800CF110
         * (wiimj2d.sav, perm 0x3C, attr 0). */
        /* CreateDir (ISFS_CreateDir 80226740): ioctl 3, same block. Caller seen: NANDSafeOpen 801D9960 ("/tmp/sys",
         * then "/tmp/sys/<tick %08x>"). */
        else if (cmd == WII_IOS_IOCTL && !strcmp(dev, "/dev/fs") && (a[1] == 9 || a[1] == 3) && a[3] == 76 && a[5] == 0 && fs_path(a[2] + 6, path)) {
            const WiiIsfsAttr at = { wii_load_u8(a[2] + 70), wii_load_u8(a[2] + 71), wii_load_u8(a[2] + 72), wii_load_u8(a[2] + 73) };
            result = wii_isfs_create(path, a[1] == 3, &at);
        }
        /* GetAttr (ISFS_GetAttr 80226BF0): ioctl 6, in {path, 64}, out 76-byte block: owner +0 (u32), group +4 (u16),
         * perms +70/71/72, attr +73. Caller seen: NANDSafeOpen 801D9960 (copies perms + attr to the temp file;
         * owner/group unused, returned as 0). A file without a stored record stops the run. */
        else if (cmd == WII_IOS_IOCTL && !strcmp(dev, "/dev/fs") && a[1] == 6 && a[3] == 64 && a[5] == 76 && fs_path(a[2], path)) {
            WiiIsfsAttr at;
            result = wii_isfs_get_attr(path, &at);
            if (result == WII_ISFS_UNMODELLED) {
                snprintf(why, sizeof why, "ISFS GetAttr(\"%s\"): no attributes recorded (not created through the HLE)", path);
                return fatal(why);
            }
            if (result == 0) {
                for (i = 0; i < 76; i++) wii_store_u8(a[4] + i, 0);
                for (i = 0; i < 64 && path[i]; i++) wii_store_u8(a[4] + 6 + i, (uint8_t)path[i]);
                wii_store_u8(a[4] + 70, at.owner_perm); wii_store_u8(a[4] + 71, at.group_perm);
                wii_store_u8(a[4] + 72, at.other_perm); wii_store_u8(a[4] + 73, at.attr);
            }
        }
        /* Rename (ISFS_Rename 80227040): ioctl 8, in 128 bytes {old path +0 (64), new path +64 (64)}, no out.
         * Caller seen: NANDSafeClose 801D9D20 (/tmp/sys/<file> onto the real save, which exists). Directories stop. */
        else if (cmd == WII_IOS_IOCTL && !strcmp(dev, "/dev/fs") && a[1] == 8 && a[3] == 128 && a[5] == 0 &&
                 fs_path(a[2], path) && fs_path(a[2] + 64, path2)) {
            result = wii_isfs_rename(path, path2);
            if (result == WII_ISFS_UNMODELLED) {
                snprintf(why, sizeof why, "ISFS Rename(\"%s\" -> \"%s\"): directory rename not modelled", path, path2);
                return fatal(why);
            }
        }
        /* Delete (ISFS_Delete 80226E90): ioctl 7, in {path, 64}, no out. Caller seen: NANDSafeClose 801D9D20 on the
         * temp file's directory (/tmp/sys, empty after the rename). A non-empty directory stops the run. */
        else if (cmd == WII_IOS_IOCTL && !strcmp(dev, "/dev/fs") && a[1] == 7 && a[3] == 64 && a[5] == 0 && fs_path(a[2], path)) {
            result = wii_isfs_delete(path);
            if (result == WII_ISFS_UNMODELLED) {
                snprintf(why, sizeof why, "ISFS Delete(\"%s\"): non-empty directory not modelled", path);
                return fatal(why);
            }
        }
        else {
            static const char* const name[8] = { "", "Open", "Close", "Read", "Write", "Seek", "Ioctl", "Ioctlv" };
            snprintf(why, sizeof why, "IOS_%s%s on \"%s\" (args 0x%X 0x%X 0x%X 0x%X 0x%X): not implemented",
                     name[cmd], async ? "Async" : "", dev, a[1], a[2], a[3], a[4], a[5]);
            return fatal(why);
        }
    }

done:
    if (wii_ios_log_hook && log_kind) {
        static const char* const nm[8] = { "", "open", "close", "read", "write", "seek", "ioctl", "ioctlv" };
        char line[256];
        if (log_kind == 1) snprintf(line, sizeof line, "open %s mode %u -> %d", path, a[1], result);
        else if (log_kind == 2) snprintf(line, sizeof line, "/dev/fs %s %u %s%s%s -> %d", nm[cmd], a[1], path, path2[0] ? " -> " : "", path2, result);
        else snprintf(line, sizeof line, "%s %s 0x%X -> %d", nm[cmd], log_dev, cmd == WII_IOS_SEEK ? a[1] : a[2], result);
        wii_ios_log_hook(line);
    }
    if (!async) {
        if (pending) return fatal("IOS: synchronous request that never completes (guest would sleep forever)");
        out->r3 = (uint32_t)result;
    } else if (!pending) {               /* queued OK (r3 = 0), then complete at once */
        out->callback = a[kArgs[cmd]];
        out->cb_arg = a[kArgs[cmd] + 1];
        out->cb_result = (uint32_t)result;
    }
    return 1;
}
