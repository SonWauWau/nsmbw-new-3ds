/*
 * wii_rel.h - Wii/GameCube REL module parser + relocation linker.
 *
 * Static recompilation strategy: RELs are PRELINKED offline at fixed guest addresses
 * (rel_prelink tool). Their code is then recompiled like part of the DOL, and at runtime
 * the game's module load is redirected so each REL lands at its fixed address.
 * Reason: recompiled C has every lis/addi address pair baked in, so the module cannot move.
 *
 * Format (big-endian): header 0x40/0x48/0x4C bytes by version, section table of
 * {u32 offset (bit0 = exec, offset 0 = bss), u32 size}, imp table of {u32 module, u32 offset},
 * relocation entries {u16 offset, u8 type, u8 section, u32 addend}.
 * Like OSLink: sections stay at file_load_address + offset, bss is placed separately.
 */
#ifndef WII_REL_H
#define WII_REL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WII_REL_MAX_SECTIONS 64
#define WII_REL_MAX_IMPORTS  64

enum {
    R_PPC_NONE = 0, R_PPC_ADDR32 = 1, R_PPC_ADDR24 = 2, R_PPC_ADDR16 = 3, R_PPC_ADDR16_LO = 4,
    R_PPC_ADDR16_HI = 5, R_PPC_ADDR16_HA = 6, R_PPC_ADDR14 = 7, R_PPC_ADDR14_BRTAKEN = 8,
    R_PPC_ADDR14_BRNTAKEN = 9, R_PPC_REL24 = 10, R_PPC_REL14 = 11, R_PPC_REL14_BRTAKEN = 12,
    R_PPC_REL14_BRNTAKEN = 13, R_DOLPHIN_NOP = 201, R_DOLPHIN_SECTION = 202, R_DOLPHIN_END = 203,
    R_DOLPHIN_MRKREF = 204
};

typedef enum {
    WII_REL_OK = 0,
    WII_REL_ERR_TOO_SMALL,
    WII_REL_ERR_VERSION,
    WII_REL_ERR_SECTION_TABLE,   /* table or section data outside file */
    WII_REL_ERR_IMP_TABLE,
    WII_REL_ERR_RELOC_STREAM,    /* relocation list runs off the file / no END */
    WII_REL_ERR_RELOC_SECTION,   /* patch section invalid or bss */
    WII_REL_ERR_RELOC_BOUNDS,    /* patch location outside its section */
    WII_REL_ERR_RELOC_TYPE,      /* unsupported relocation type */
    WII_REL_ERR_RELOC_RANGE,     /* value does not fit the field */
    WII_REL_ERR_UNRESOLVED,      /* import from a module the resolver does not know */
    WII_REL_ERR_TARGET_SECTION   /* target section index invalid */
} WiiRelError;

typedef struct {
    uint32_t offset;     /* file offset, exec bit stripped; 0 for bss */
    uint32_t size;
    int      exec;
    int      bss;
} WiiRelSection;

typedef struct {
    uint32_t id, num_sections, section_info_offset, name_offset, name_size, version;
    uint32_t bss_size, rel_offset, imp_offset, imp_size;
    uint8_t  prolog_section, epilog_section, unresolved_section, bss_section;
    uint32_t prolog, epilog, unresolved, align, bss_align, fix_size;
    WiiRelSection sections[WII_REL_MAX_SECTIONS];
    uint32_t imp_count;
    uint32_t imp_module[WII_REL_MAX_IMPORTS];
    uint32_t imp_rel_offset[WII_REL_MAX_IMPORTS];
} WiiRel;

/* Where each of THIS module's sections lives: guest address + host pointer to its bytes. */
typedef struct { uint32_t addr; uint8_t* host; } WiiRelPlaced;

/* Return the guest base address of `section` in module `module_id` (never called for 0 = main.dol).
 * Return 0 from the function itself if the module is unknown. */
typedef int (*wii_rel_resolve_fn)(void* user, uint32_t module_id, uint32_t section, uint32_t* out_base);

typedef struct {
    uint32_t applied;               /* relocations written */
    uint32_t by_type[256];
    uint32_t error_module;          /* filled on error */
    uint32_t error_section;
    uint32_t error_offset;
    uint32_t error_type;
} WiiRelReport;

const char* wii_rel_error_string(WiiRelError e);
WiiRelError wii_rel_parse(const uint8_t* file, size_t size, WiiRel* out);

/* OSLink-style layout: non-bss sections at load_addr + offset, bss sections packed from bss_addr. */
void wii_rel_layout(const WiiRel* rel, uint32_t load_addr, uint32_t bss_addr, uint32_t out_addr[WII_REL_MAX_SECTIONS]);

/* Apply every import list. `placed` has num_sections entries (bss host may be NULL).
 * `file` is the ORIGINAL file (relocation lists are read from it); patches go to placed[].host. */
WiiRelError wii_rel_relocate(const WiiRel* rel, const uint8_t* file, size_t size, const WiiRelPlaced* placed,
                             wii_rel_resolve_fn resolve, void* user, WiiRelReport* report);

/* wii_rel_runtime.c (needs wii_mem): copy a prelinked image to load_addr and zero its bss.
 * Returns 0 if either range is not plain guest RAM. Both ranges must fit inside MEM1 or MEM2. */
int wii_rel_install(const uint8_t* image, uint32_t size, uint32_t load_addr, uint32_t bss_addr, uint32_t bss_size);

#ifdef __cplusplus
}
#endif
#endif
