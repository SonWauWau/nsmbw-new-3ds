/*
 * rel_check - compares a decompressed REL + wii_rel_relocate with what the GAME's own LZ decoder and the
 * recompiled SDK OSLink left in guest memory (launcher --dump-ram, taken after the game linked the module).
 *
 * usage: rel_check <module.rel> <ram dump> <guest header address> [loaded module ids, e.g. 0,1]
 *   The dump is MEM1 + module RAM (WII_MEM1_MAP_SIZE) followed by MEM2 (WII_MEM2_SIZE).
 *   Imports from modules not in the loaded list (default: 0 and the module itself) are left unapplied,
 *   because OSLink only patches those once the other module is linked.
 * Reads the section addresses and the bss address from the linked header in the dump, relocates our copy
 * at exactly those addresses, then compares every byte of every non-bss section and checks bss is zero.
 * Exit 0 = identical. Proves: our decoder and relocator agree with the game's on this module, nothing more.
 */
#include "wii_rel.h"
#include "wii_mem.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t* dump;
static size_t dump_n;

static uint8_t* load(const char* p, size_t* n)
{
    FILE* f = fopen(p, "rb"); long sz; uint8_t* b;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); sz = ftell(f); fseek(f, 0, SEEK_SET);
    b = (uint8_t*)malloc(sz ? (size_t)sz : 1);
    if (!b || fread(b, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); free(b); return NULL; }
    fclose(f); *n = (size_t)sz; return b;
}
static uint8_t* at(uint32_t a, uint32_t n)
{
    uint32_t p = a & WII_PHYS_MASK;
    if (p <= WII_MEM1_MAP_SIZE - n) return dump + p;
    if (p >= WII_MEM2_PHYS && p - WII_MEM2_PHYS <= WII_MEM2_SIZE - n) return dump + WII_MEM1_MAP_SIZE + (p - WII_MEM2_PHYS);
    return NULL;
}
static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

int main(int argc, char** argv)
{
    size_t n;
    uint8_t *file, *img, *h;
    WiiRel rel, keep;
    WiiRelPlaced placed[WII_REL_MAX_SECTIONS];
    WiiRelReport rep;
    WiiRelError e;
    uint32_t hdr, sect_tab, s, i, loaded[16], nloaded = 0, bad = 0, compared = 0;
    if (argc < 4) { fprintf(stderr, "usage: %s module.rel ram.bin header_addr [ids]\n", argv[0]); return 2; }
    if (!(file = load(argv[1], &n))) { perror(argv[1]); return 2; }
    if (!(dump = load(argv[2], &dump_n)) || dump_n != (size_t)WII_MEM1_MAP_SIZE + WII_MEM2_SIZE) {
        fprintf(stderr, "%s: not a --dump-ram file of this build\n", argv[2]); return 2;
    }
    hdr = (uint32_t)strtoul(argv[3], NULL, 0);
    if ((e = wii_rel_parse(file, n, &rel))) { fprintf(stderr, "%s: %s\n", argv[1], wii_rel_error_string(e)); return 2; }
    if (argc > 4) { char* t = strtok(argv[4], ","); while (t && nloaded < 16) { loaded[nloaded++] = (uint32_t)strtoul(t, NULL, 0); t = strtok(NULL, ","); } }
    else { loaded[nloaded++] = 0; loaded[nloaded++] = rel.id; }

    if (!(h = at(hdr, 0x4C)) || rd32(h) != rel.id) { fprintf(stderr, "no module %u header at 0x%08X\n", rel.id, hdr); return 1; }
    sect_tab = rd32(h + 16);                     /* absolute after OSLink */
    if (!at(sect_tab, 8 * rel.num_sections)) { fprintf(stderr, "section table 0x%08X not in RAM\n", sect_tab); return 1; }
    for (s = 0; s < rel.num_sections; s++) {
        const uint8_t* se = at(sect_tab + 8 * s, 8);
        const uint32_t a = rd32(se) & ~1u;
        placed[s].addr = a;
        placed[s].host = NULL;
        if (rel.sections[s].size && !rel.sections[s].bss && a != hdr + rel.sections[s].offset) {
            printf("section %u at 0x%08X, expected header + 0x%X = 0x%08X\n", s, a, rel.sections[s].offset, hdr + rel.sections[s].offset);
            bad++;
        }
    }
    keep = rel;                                  /* drop imports of modules that were not linked yet */
    keep.imp_count = 0;
    for (i = 0; i < rel.imp_count; i++) {
        uint32_t k, ok = 0;
        for (k = 0; k < nloaded; k++) ok |= rel.imp_module[i] == loaded[k];
        if (ok) { keep.imp_module[keep.imp_count] = rel.imp_module[i]; keep.imp_rel_offset[keep.imp_count++] = rel.imp_rel_offset[i]; }
    }
    img = (uint8_t*)malloc(n);
    memcpy(img, file, n);
    for (s = 0; s < rel.num_sections; s++) if (!rel.sections[s].bss) placed[s].host = img + rel.sections[s].offset;
    if ((e = wii_rel_relocate(&keep, file, n, placed, NULL, NULL, &rep))) {
        fprintf(stderr, "relocate: %s (module %u section %u offset 0x%X type %u)\n", wii_rel_error_string(e),
                rep.error_module, rep.error_section, rep.error_offset, rep.error_type);
        return 1;
    }
    for (s = 0; s < rel.num_sections; s++) {
        const WiiRelSection* sec = &rel.sections[s];
        const uint8_t* g;
        uint32_t k;
        if (!sec->size) continue;
        if (!(g = at(placed[s].addr, sec->size))) { printf("section %u not in RAM\n", s); bad++; continue; }
        for (k = 0; k < sec->size; k++) {
            const uint8_t want = sec->bss ? 0 : img[sec->offset + k];
            compared++;
            if (g[k] != want && bad++ < 20)
                printf("section %u +0x%X (0x%08X): game 0x%02X, ours 0x%02X\n", s, k, placed[s].addr + k, g[k], want);
        }
    }
    printf("module %u: %u relocations applied (imports from %u of %u modules), %u bytes compared, %u differ\n",
           rel.id, rep.applied, keep.imp_count, rel.imp_count, compared, bad);
    return bad != 0;
}
