/*
 * wii_isfs.h - the part of the Wii NAND file system the game writes to: its own title directory
 * (/title/00010000/<game id hex>/...) and /tmp/..., stored under a host folder (private_saves/, gitignored:
 * wauwau's save data, never in a zip or a handoff). wii_ios.c answers /dev/fs requests with these helpers.
 * Every other NAND path is refused (wii_isfs_path returns 0) and wii_ios.c stops the run.
 *
 * Error numbers are the IOS FS ones the game's SDK expects, checked against its ISFS->NAND table at
 * 0x802F6B38 (nandConvertErrorCode 801DA570): -101 -> NAND -8, -102 -> -1, -105 -> -6 EXISTS,
 * -106 -> -12 NOEXISTS. nandGetType (801DAB90) reads ReadDir -101 as "this path is a file".
 * WII_ISFS_UNMODELLED (positive) = a case whose IOS behaviour is not known well enough: the caller stops.
 *
 * From memory of IOS / Dolphin, not checked against the game: /tmp is emptied at boot; a seek past the end
 * of a file fails with -101; rename onto an existing file replaces it; GetUsage counts 16 KB clusters.
 * Not stored: owner and group IDs (GetAttr returns 0 for both; NANDSafeOpen 801D9960 never reads them).
 */
#ifndef WII_ISFS_H
#define WII_ISFS_H
#include <stdint.h>
#include <stdio.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WII_ISFS_EINVAL      (-101)
#define WII_ISFS_EACCESS     (-102)
#define WII_ISFS_EEXIST      (-105)
#define WII_ISFS_ENOENT      (-106)
#define WII_ISFS_UNMODELLED  1

/* Host folder for the NAND tree and the title whose directory is served. Creates <root>/title/<hi>/<lo>/data
 * like ES does when a title is launched (it exists, empty, before the first save), creates and empties
 * <root>/tmp, loads <root>/isfs_attrs.txt. 1 = ok. */
int  wii_isfs_init(const char* root, uint32_t title_hi, uint32_t title_lo);
const char* wii_isfs_root(void);

/* NAND path -> host path in out (size n). 0 if the path is not served (outside the title dir and /tmp,
 * not absolute, "." / ".." components, longer than 63 characters, characters other than [A-Za-z0-9._-]). */
int  wii_isfs_path(const char* nand, char* out, unsigned n);

/* ReadDir in count mode: 0 + *count for a directory, -101 for a file, -106 if missing. */
int32_t wii_isfs_read_dir_count(const char* nand, uint32_t* count);

/* GetUsage (ioctlv 12): 16 KB blocks (sum of ceil(size / 16 KB) over files) and inodes (every file and
 * directory, the directory itself included) under a path. `system_ok` also allows read-only paths outside
 * the served tree, which only ever exist here as ancestors of it (e.g. /title/00010000). 0, or -106 if missing. */
int32_t wii_isfs_usage(const char* nand, int system_ok, uint32_t* blocks, uint32_t* inodes);

typedef struct { uint8_t owner_perm, group_perm, other_perm, attr; } WiiIsfsAttr;

/* CreateFile / CreateDir: 0, -105 if the path exists, -106 if the parent directory is missing. */
int32_t wii_isfs_create(const char* nand, int dir, const WiiIsfsAttr* attr);
/* GetAttr: 0, -106 if missing, UNMODELLED if the path exists but was not created through wii_isfs. */
int32_t wii_isfs_get_attr(const char* nand, WiiIsfsAttr* attr);
/* Delete: 0, -106; UNMODELLED for a non-empty directory. */
int32_t wii_isfs_delete(const char* nand);
/* Rename a file: 0, -106 (source or destination parent missing); replaces an existing destination file.
 * UNMODELLED for directories or a directory in the way. */
int32_t wii_isfs_rename(const char* from, const char* to);
/* Tests only: 1 = renaming onto an existing file fails, as on the 3DS (wii_isfs.c, replace_file). */
extern int wii_isfs_test_fat;
/* Open a file: mode 1 read, 2 write, 3 read+write (never truncates). *err = 0, -106, or UNMODELLED (directory,
 * other mode). */
FILE*   wii_isfs_open(const char* nand, unsigned mode, int32_t* err);
/* Seek on an open file: new position, or -101 for a bad whence or a position outside [0, size]. */
int32_t wii_isfs_seek(FILE* f, int32_t offset, uint32_t whence);

#ifdef __cplusplus
}
#endif
#endif
