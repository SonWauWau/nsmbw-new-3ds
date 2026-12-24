#include "wii_dol.h"
#include "wii_mem.h"

static uint32_t be32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

const char* wii_dol_error_string(WiiDolError e)
{
    switch (e) {
    case WII_DOL_OK:                  return "ok";
    case WII_DOL_ERR_TOO_SMALL:       return "file smaller than DOL header";
    case WII_DOL_ERR_SECTION_IN_FILE: return "section data outside file";
    case WII_DOL_ERR_SECTION_ADDRESS: return "section address outside MEM1/MEM2";
    case WII_DOL_ERR_SECTION_OVERLAP: return "sections overlap in guest memory";
    case WII_DOL_ERR_BSS_ADDRESS:     return "BSS outside MEM1/MEM2";
    case WII_DOL_ERR_BSS_OVERLAP:     return "BSS overlaps a section";
    case WII_DOL_ERR_ENTRY:           return "entry point not in a text section";
    case WII_DOL_ERR_MISALIGNED:      return "text section not 4-byte aligned";
    case WII_DOL_ERR_NO_SECTIONS:     return "DOL has no sections";
    }
    return "unknown error";
}

/* Does [addr, addr+size) lie fully inside MEM1 or fully inside MEM2 (cached or uncached view)? */
static int range_in_ram(uint32_t addr, uint32_t size)
{
    uint32_t p = addr & WII_PHYS_MASK;
    if (size == 0) return 1;
    if (p < WII_MEM1_SIZE)                          return size <= WII_MEM1_SIZE - p;
    if (p >= WII_MEM2_PHYS && p - WII_MEM2_PHYS < WII_MEM2_SIZE)
                                                    return size <= WII_MEM2_SIZE - (p - WII_MEM2_PHYS);
    return 0;
}

/* Overlap test on physical addresses, overflow safe. */
static int overlaps(uint32_t a, uint32_t asz, uint32_t b, uint32_t bsz)
{
    uint32_t pa = a & WII_PHYS_MASK, pb = b & WII_PHYS_MASK;
    if (asz == 0 || bsz == 0) return 0;
    return pa < pb + bsz && pb < pa + asz;   /* sizes already validated to fit in RAM */
}

WiiDolError wii_dol_parse(const uint8_t* f, size_t n, WiiDol* out)
{
    int i;
    memset(out, 0, sizeof(*out));
    if (n < WII_DOL_HEADER_SIZE) return WII_DOL_ERR_TOO_SMALL;

    out->bss_address  = be32(f + 0xD8);
    out->bss_size     = be32(f + 0xDC);
    out->entry_point  = be32(f + 0xE0);
    out->text_start   = 0xFFFFFFFFu;

    for (i = 0; i < WII_DOL_SECTIONS; i++) {
        uint32_t off  = be32(f + 0x00 + 4u * (uint32_t)i);
        uint32_t addr = be32(f + 0x48 + 4u * (uint32_t)i);
        uint32_t size = be32(f + 0x90 + 4u * (uint32_t)i);
        WiiDolSection* s;
        int j;
        if (size == 0) continue;

        if (off < WII_DOL_HEADER_SIZE || off > n || size > n - off) return WII_DOL_ERR_SECTION_IN_FILE;
        if (!range_in_ram(addr, size))                              return WII_DOL_ERR_SECTION_ADDRESS;
        if (i < WII_DOL_TEXT_SECTIONS && ((addr | off | size) & 3u)) return WII_DOL_ERR_MISALIGNED;

        for (j = 0; j < out->section_count; j++)
            if (overlaps(addr, size, out->sections[j].address, out->sections[j].size))
                return WII_DOL_ERR_SECTION_OVERLAP;

        s = &out->sections[out->section_count++];
        s->file_offset = off; s->address = addr; s->size = size;
        s->is_text = i < WII_DOL_TEXT_SECTIONS; s->index = i;

        if (s->is_text) {
            if (addr < out->text_start)         out->text_start = addr;
            if (addr + size > out->text_end)    out->text_end = addr + size;
        }
    }

    if (out->section_count == 0) return WII_DOL_ERR_NO_SECTIONS;

    if (out->bss_size) {
        if (!range_in_ram(out->bss_address, out->bss_size)) return WII_DOL_ERR_BSS_ADDRESS;
        /* Real Nintendo DOLs: the BSS range spans .sdata/.sdata2 (data sections live
           inside it). That's legal; the loader zeroes BSS first, then copies sections. */
    }

    {   /* entry must be 4-aligned and inside a text section */
        int ok = 0;
        for (i = 0; i < out->section_count; i++) {
            const WiiDolSection* s = &out->sections[i];
            if (s->is_text && out->entry_point >= s->address && out->entry_point - s->address < s->size) ok = 1;
        }
        if (!ok || (out->entry_point & 3u)) return WII_DOL_ERR_ENTRY;
    }
    if (out->text_start == 0xFFFFFFFFu) out->text_start = 0;
    return WII_DOL_OK;
}

WiiDolError wii_dol_load(const WiiDol* dol, const uint8_t* f, size_t n)
{
    int i;
    if (dol->bss_size) {   /* zero first: sections inside the BSS range must survive */
        uint8_t* dst = wii_translate(dol->bss_address, dol->bss_size);
        if (!dst) return WII_DOL_ERR_BSS_ADDRESS;
        memset(dst, 0, dol->bss_size);
    }
    for (i = 0; i < dol->section_count; i++) {
        const WiiDolSection* s = &dol->sections[i];
        uint8_t* dst = wii_translate(s->address, s->size);
        if (!dst) return WII_DOL_ERR_SECTION_ADDRESS;
        if (s->file_offset > n || s->size > n - s->file_offset) return WII_DOL_ERR_SECTION_IN_FILE;
        memcpy(dst, f + s->file_offset, s->size);   /* raw copy: guest memory stays big-endian */
    }
    return WII_DOL_OK;
}
