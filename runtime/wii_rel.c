#include "wii_rel.h"
#include <string.h>

static uint32_t rd32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static uint16_t rd16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }
static void wr32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void wr16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }

const char* wii_rel_error_string(WiiRelError e)
{
    switch (e) {
    case WII_REL_OK:                 return "ok";
    case WII_REL_ERR_TOO_SMALL:      return "file smaller than REL header";
    case WII_REL_ERR_VERSION:        return "unsupported REL version";
    case WII_REL_ERR_SECTION_TABLE:  return "section table or section data outside file";
    case WII_REL_ERR_IMP_TABLE:      return "imp table outside file or too large";
    case WII_REL_ERR_RELOC_STREAM:   return "relocation list runs past end of file";
    case WII_REL_ERR_RELOC_SECTION:  return "relocation patches an invalid or bss section";
    case WII_REL_ERR_RELOC_BOUNDS:   return "relocation patch location outside section";
    case WII_REL_ERR_RELOC_TYPE:     return "unsupported relocation type";
    case WII_REL_ERR_RELOC_RANGE:    return "relocation value does not fit field";
    case WII_REL_ERR_UNRESOLVED:     return "import from unknown module";
    case WII_REL_ERR_TARGET_SECTION: return "relocation targets invalid section";
    }
    return "unknown error";
}

WiiRelError wii_rel_parse(const uint8_t* f, size_t n, WiiRel* r)
{
    uint32_t i, hdr;
    memset(r, 0, sizeof(*r));
    if (n < 0x40) return WII_REL_ERR_TOO_SMALL;
    r->id = rd32(f + 0x00);
    r->num_sections = rd32(f + 0x0C);
    r->section_info_offset = rd32(f + 0x10);
    r->name_offset = rd32(f + 0x14);
    r->name_size = rd32(f + 0x18);
    r->version = rd32(f + 0x1C);
    r->bss_size = rd32(f + 0x20);
    r->rel_offset = rd32(f + 0x24);
    r->imp_offset = rd32(f + 0x28);
    r->imp_size = rd32(f + 0x2C);
    r->prolog_section = f[0x30]; r->epilog_section = f[0x31];
    r->unresolved_section = f[0x32]; r->bss_section = f[0x33];
    r->prolog = rd32(f + 0x34); r->epilog = rd32(f + 0x38); r->unresolved = rd32(f + 0x3C);
    if (r->version < 1 || r->version > 3) return WII_REL_ERR_VERSION;
    hdr = r->version == 1 ? 0x40u : r->version == 2 ? 0x48u : 0x4Cu;
    if (n < hdr) return WII_REL_ERR_TOO_SMALL;
    if (r->version >= 2) { r->align = rd32(f + 0x40); r->bss_align = rd32(f + 0x44); }
    if (r->version >= 3) r->fix_size = rd32(f + 0x48);

    if (r->num_sections == 0 || r->num_sections > WII_REL_MAX_SECTIONS) return WII_REL_ERR_SECTION_TABLE;
    if (r->section_info_offset > n || (size_t)r->num_sections * 8 > n - r->section_info_offset) return WII_REL_ERR_SECTION_TABLE;
    for (i = 0; i < r->num_sections; i++) {
        const uint8_t* e = f + r->section_info_offset + 8 * i;
        uint32_t off = rd32(e), size = rd32(e + 4);
        WiiRelSection* s = &r->sections[i];
        s->exec = (int)(off & 1u);
        s->offset = off & ~1u;
        s->size = size;
        s->bss = (s->offset == 0 && size != 0);
        if (!s->bss && size && (s->offset > n || size > n - s->offset)) return WII_REL_ERR_SECTION_TABLE;
    }
    if (r->imp_size % 8 || r->imp_size / 8 > WII_REL_MAX_IMPORTS) return WII_REL_ERR_IMP_TABLE;
    if (r->imp_size && (r->imp_offset > n || r->imp_size > n - r->imp_offset)) return WII_REL_ERR_IMP_TABLE;
    r->imp_count = r->imp_size / 8;
    for (i = 0; i < r->imp_count; i++) {
        r->imp_module[i] = rd32(f + r->imp_offset + 8 * i);
        r->imp_rel_offset[i] = rd32(f + r->imp_offset + 8 * i + 4);
        if (r->imp_rel_offset[i] > n) return WII_REL_ERR_IMP_TABLE;
    }
    return WII_REL_OK;
}

void wii_rel_layout(const WiiRel* r, uint32_t load_addr, uint32_t bss_addr, uint32_t out[WII_REL_MAX_SECTIONS])
{
    uint32_t i, bss = bss_addr;
    uint32_t a = r->bss_align ? r->bss_align : 32u;   /* bss_align is a byte alignment in practice; 32 if v1 */
    if (a & (a - 1)) a = 32;
    for (i = 0; i < r->num_sections; i++) {
        const WiiRelSection* s = &r->sections[i];
        if (s->bss) { bss = (bss + a - 1) & ~(a - 1); out[i] = bss; bss += s->size; }
        else        out[i] = s->size ? load_addr + s->offset : 0;
    }
}

static int fits_signed(int64_t v, int bits) { return v >= -((int64_t)1 << (bits - 1)) && v < ((int64_t)1 << (bits - 1)); }

WiiRelError wii_rel_relocate(const WiiRel* r, const uint8_t* f, size_t n, const WiiRelPlaced* placed,
                             wii_rel_resolve_fn resolve, void* user, WiiRelReport* rep)
{
    uint32_t i;
    WiiRelReport dummy;
    if (!rep) rep = &dummy;
    memset(rep, 0, sizeof(*rep));

    for (i = 0; i < r->imp_count; i++) {
        uint32_t mod = r->imp_module[i];
        size_t p = r->imp_rel_offset[i];
        int cur = -1;
        uint32_t pos = 0;
        for (;;) {
            uint32_t delta, type, sec, addend, S = 0, A, w;
            uint8_t* host;
            if (p > n || n - p < 8) return WII_REL_ERR_RELOC_STREAM;
            delta = rd16(f + p); type = f[p + 2]; sec = f[p + 3]; addend = rd32(f + p + 4);
            p += 8;
            if (type == R_DOLPHIN_END) break;
            if (type == R_DOLPHIN_SECTION) {
                if (sec >= r->num_sections || r->sections[sec].bss || r->sections[sec].size == 0) {
                    rep->error_module = mod; rep->error_section = sec; rep->error_type = type;
                    return WII_REL_ERR_RELOC_SECTION;
                }
                cur = (int)sec; pos = 0; continue;
            }
            pos += delta;                                   /* every other entry advances, like OSLink */
            if (type == R_PPC_NONE || type == R_DOLPHIN_NOP || type == R_DOLPHIN_MRKREF) continue;

            rep->error_module = mod; rep->error_section = (uint32_t)cur; rep->error_offset = pos; rep->error_type = type;
            if (cur < 0) return WII_REL_ERR_RELOC_SECTION;
            {
                uint32_t need = (type >= R_PPC_ADDR16 && type <= R_PPC_ADDR16_HA) ? 2u : 4u;
                if (pos > r->sections[cur].size || need > r->sections[cur].size - pos) return WII_REL_ERR_RELOC_BOUNDS;
            }
            /* target address */
            if (mod == 0) S = addend;
            else {
                uint32_t base;
                if (mod == r->id) {
                    if (sec >= r->num_sections || r->sections[sec].size == 0) return WII_REL_ERR_TARGET_SECTION;
                    base = placed[sec].addr;
                } else if (!resolve || !resolve(user, mod, sec, &base)) {
                    return WII_REL_ERR_UNRESOLVED;
                }
                S = base + addend;
            }
            A = placed[cur].addr + pos;
            host = placed[cur].host + pos;
            switch (type) {
            case R_PPC_ADDR32: wr32(host, S); break;
            case R_PPC_ADDR24:
                if (!fits_signed((int32_t)S, 26) || (S & 3)) return WII_REL_ERR_RELOC_RANGE;
                w = rd32(host); wr32(host, (w & ~0x03FFFFFCu) | (S & 0x03FFFFFCu)); break;
            case R_PPC_ADDR16:
                if (!(S <= 0xFFFFu || fits_signed((int32_t)S, 16))) return WII_REL_ERR_RELOC_RANGE;
                wr16(host, (uint16_t)S); break;
            case R_PPC_ADDR16_LO: wr16(host, (uint16_t)S); break;
            case R_PPC_ADDR16_HI: wr16(host, (uint16_t)(S >> 16)); break;
            case R_PPC_ADDR16_HA: wr16(host, (uint16_t)((S + 0x8000u) >> 16)); break;
            case R_PPC_ADDR14: case R_PPC_ADDR14_BRTAKEN: case R_PPC_ADDR14_BRNTAKEN:
                if (!fits_signed((int32_t)S, 16) || (S & 3)) return WII_REL_ERR_RELOC_RANGE;
                w = rd32(host); wr32(host, (w & ~0xFFFCu) | (S & 0xFFFCu)); break;
            case R_PPC_REL24: {
                int64_t d = (int64_t)(int32_t)(S - A);
                if (!fits_signed(d, 26) || (d & 3)) return WII_REL_ERR_RELOC_RANGE;
                w = rd32(host); wr32(host, (w & ~0x03FFFFFCu) | ((uint32_t)d & 0x03FFFFFCu)); break;
            }
            case R_PPC_REL14: case R_PPC_REL14_BRTAKEN: case R_PPC_REL14_BRNTAKEN: {
                int64_t d = (int64_t)(int32_t)(S - A);
                if (!fits_signed(d, 16) || (d & 3)) return WII_REL_ERR_RELOC_RANGE;
                w = rd32(host); wr32(host, (w & ~0xFFFCu) | ((uint32_t)d & 0xFFFCu)); break;
            }
            default: return WII_REL_ERR_RELOC_TYPE;
            }
            rep->applied++; rep->by_type[type]++;
        }
    }
    memset(&rep->error_module, 0, 4 * sizeof(uint32_t));
    return WII_REL_OK;
}
