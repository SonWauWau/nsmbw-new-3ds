/*
 * wii_dol.h - Nintendo GameCube/Wii DOL executable parser + loader.
 *
 * DOL header (0x100 bytes, all fields big-endian u32):
 *   0x00  offsets[18]   file offsets of 7 text + 11 data sections
 *   0x48  addresses[18] guest load addresses
 *   0x90  sizes[18]     section sizes (0 = unused)
 *   0xD8  bss_address
 *   0xDC  bss_size
 *   0xE0  entry_point
 *   0xE4  padding (0x1C bytes)
 * Sections 0..6 are text (code), 7..17 are data.
 */
#ifndef WII_DOL_H
#define WII_DOL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WII_DOL_HEADER_SIZE   0x100u
#define WII_DOL_TEXT_SECTIONS 7
#define WII_DOL_DATA_SECTIONS 11
#define WII_DOL_SECTIONS      (WII_DOL_TEXT_SECTIONS + WII_DOL_DATA_SECTIONS)

typedef enum {
    WII_DOL_OK = 0,
    WII_DOL_ERR_TOO_SMALL,        /* file shorter than the header */
    WII_DOL_ERR_SECTION_IN_FILE,  /* section data runs past end of file / offset inside header */
    WII_DOL_ERR_SECTION_ADDRESS,  /* section does not fit in MEM1/MEM2 */
    WII_DOL_ERR_SECTION_OVERLAP,  /* two sections overlap in guest memory */
    WII_DOL_ERR_BSS_ADDRESS,      /* BSS does not fit in MEM1/MEM2 */
    WII_DOL_ERR_BSS_OVERLAP,      /* BSS overlaps a section */
    WII_DOL_ERR_ENTRY,            /* entry point not inside a text section */
    WII_DOL_ERR_MISALIGNED,       /* address or offset not 4-byte aligned (text) */
    WII_DOL_ERR_NO_SECTIONS       /* nothing to load */
} WiiDolError;

typedef struct {
    uint32_t file_offset;
    uint32_t address;
    uint32_t size;
    int      is_text;
    int      index;               /* original slot 0..17 */
} WiiDolSection;

typedef struct {
    WiiDolSection sections[WII_DOL_SECTIONS]; /* only used (size > 0) ones, packed from 0 */
    int      section_count;
    uint32_t bss_address;
    uint32_t bss_size;
    uint32_t entry_point;
    uint32_t text_start;          /* lowest text address  */
    uint32_t text_end;            /* one past highest text address */
} WiiDol;

const char* wii_dol_error_string(WiiDolError e);

/* Validates and parses the header. Does not touch guest memory. */
WiiDolError wii_dol_parse(const uint8_t* file, size_t file_size, WiiDol* out);

/* Copies all sections into guest memory (wii_mem must be initialised) and zeroes BSS. */
WiiDolError wii_dol_load(const WiiDol* dol, const uint8_t* file, size_t file_size);

#ifdef __cplusplus
}
#endif
#endif
