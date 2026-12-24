/*
 * wii_ios.h - IOS (Starlet) HLE at the level of the SDK's IOS_* client functions. No IPC mailbox is
 * emulated: each hooked function lands in wii_ios_call() with the guest's argument registers.
 *
 * Policy: only requests that were identified in the game's code are answered. Anything else is
 * reported through wii_ios_fatal_hook and must be implemented on purpose; success is never faked.
 * Async requests complete immediately: the caller (hook) runs the guest callback before returning.
 * On hardware the callback comes later from an interrupt, so code that depends on that order will
 * need a deferred queue once interrupts exist.
 */
#ifndef WII_IOS_H
#define WII_IOS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* IPC command numbers, as the SDK writes them into word 0 of its request block. */
enum { WII_IOS_OPEN = 1, WII_IOS_CLOSE, WII_IOS_READ, WII_IOS_WRITE, WII_IOS_SEEK, WII_IOS_IOCTL, WII_IOS_IOCTLV };
#define WII_IOS_EINVAL (-4)     /* what the SDK itself returns for bad arguments */
#define WII_IOS_MAX_FD 32

typedef struct WiiIosResult {
    uint32_t r3;          /* return value of the hooked function */
    uint32_t callback;    /* guest function to call now, 0 = none */
    uint32_t cb_result;   /* its r3 */
    uint32_t cb_arg;      /* its r4 */
} WiiIosResult;

/* args = guest r3..r10 of the hooked function. Returns 1, or 0 after calling the fatal hook. */
int  wii_ios_call(int cmd, int async, const uint32_t args[8], WiiIosResult* out);
void wii_ios_reset(void);
/* Directory holding the imported NAND files (nand_import.py). Only SYSCONF and setting.txt are served,
 * read-only. NULL or a missing file = fatal on open. */
void wii_ios_set_nand(const char* dir);
const char* wii_ios_fd_path(int fd);           /* NULL if not open */
extern void (*wii_ios_fatal_hook)(const char* why);
/* Optional: one line per save-folder open, /dev/fs request and save-folder fd request, after it completes. */
extern void (*wii_ios_log_hook)(const char* line);

#ifdef __cplusplus
}
#endif
#endif
