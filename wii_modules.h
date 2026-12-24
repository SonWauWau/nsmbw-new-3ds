/*
 * wii_modules.h - the game's REL modules at run time (step 3 of the REL plan, HANDOFF.md item 3).
 *
 * rel_prelink put every module, already relocated, at a fixed address in module RAM (0x81800000+) and wrote
 * <dir>/modules.toml, <dir>/<id>.rel (decompressed original) and <dir>/<id>.linked.bin (the image XenonRecomp
 * recompiled). The game still decompresses each .rel.LZ into its own heap and calls OSLink on that buffer.
 * wii_modules_link() replaces the OSLink body (801B1C30) as a whole:
 *   1. the game's buffer must equal <id>.rel byte for byte (proves the game loaded the module we recompiled);
 *   2. the prelinked image is copied to module RAM and its bss zeroed (the recompiled code runs there);
 *   3. the game's header is rewritten the way OSLink does it (queue at 0x800030C8/CC, offsets made absolute,
 *      prolog/epilog/unresolved = function addresses, fixed: impSize cut, the game's bss buffer zeroed), except
 *      that every section address points into module RAM. So header+52 (what the loader calls) is the
 *      recompiled prolog. No relocation is applied at run time: prelink already did all of them.
 */
#ifndef WII_MODULES_H
#define WII_MODULES_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Reads <dir>/modules.toml and every module's .rel + linked image. 1 = ok, 0 = see wii_modules_error(). */
int         wii_modules_open(const char* dir);
void        wii_modules_close(void);
const char* wii_modules_error(void);
unsigned    wii_modules_count(void);

typedef struct {
    uint32_t id, load_address, image_size, bss_address, bss_size, prolog, epilog, unresolved, rel_size;
    int      linked;
} WiiModuleInfo;
const WiiModuleInfo* wii_modules_get(unsigned i);
const WiiModuleInfo* wii_modules_find(uint32_t id);

/* OSLink (fixed 0) / OSLinkFixed (fixed 1) on the game's module header `hdr` with bss buffer `bss`.
 * NULL = linked (the SDK returns TRUE); otherwise why the run must stop (unknown module, buffer differs from
 * our .rel, module already linked, header not version 1-3, more than one bss section, memory out of range). */
const char* wii_modules_link(uint32_t hdr, uint32_t bss, int fixed);

/* Guest addresses of the SDK module queue (OSModuleQueue head/tail) and the string table pointer. */
#define WII_MODULE_QUEUE_HEAD   0x800030C8u
#define WII_MODULE_QUEUE_TAIL   0x800030CCu
#define WII_MODULE_STRING_TABLE 0x800030D0u

/* where the module buffers come from (default malloc / free; the 3DS launcher points them at the linear heap) */
extern void* (*wii_modules_alloc)(size_t);
extern void (*wii_modules_free)(void*);
#ifdef __cplusplus
}
#endif
#endif
