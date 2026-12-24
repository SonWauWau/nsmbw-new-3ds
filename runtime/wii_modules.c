/* wii_modules.c - see wii_modules.h. */
#include "wii_modules.h"
#include "wii_mem.h"
#include "wii_rel.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_MODULES 16

typedef struct {
    WiiModuleInfo info;
    char          image_name[256];
    uint8_t*      rel;       /* decompressed original */
    uint8_t*      image;     /* prelinked, image_size bytes */
    WiiRel        parsed;
} Module;

static Module   g_mod[MAX_MODULES];
static unsigned g_count;
static char     g_err[512];

const char* wii_modules_error(void) { return g_err; }
unsigned    wii_modules_count(void) { return g_count; }
const WiiModuleInfo* wii_modules_get(unsigned i) { return i < g_count ? &g_mod[i].info : NULL; }
const WiiModuleInfo* wii_modules_find(uint32_t id)
{
    unsigned i;
    for (i = 0; i < g_count; i++) if (g_mod[i].info.id == id) return &g_mod[i].info;
    return NULL;
}
static Module* find(uint32_t id)
{
    unsigned i;
    for (i = 0; i < g_count; i++) if (g_mod[i].info.id == id) return &g_mod[i];
    return NULL;
}

/* 2 copies of every module (decompressed .rel + prelinked image) = 11.6 MB for NSMBW: the 3DS puts them in the
 * linear heap (main.c), because the application heap is only 96 MB on hardware (2026-12-14) */
void* (*wii_modules_alloc)(size_t) = malloc;
void (*wii_modules_free)(void*) = free;

void wii_modules_close(void)
{
    unsigned i;
    for (i = 0; i < g_count; i++) { wii_modules_free(g_mod[i].rel); wii_modules_free(g_mod[i].image); }
    memset(g_mod, 0, sizeof g_mod);
    g_count = 0;
}

static uint8_t* slurp(const char* path, uint32_t* n)
{
    FILE* f = fopen(path, "rb");
    long sz;
    uint8_t* b;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) || (sz = ftell(f)) < 0 || sz > 0x2000000 || fseek(f, 0, SEEK_SET)) { fclose(f); return NULL; }
    b = (uint8_t*)wii_modules_alloc(sz ? (size_t)sz : 1);
    if (b && fread(b, 1, (size_t)sz, f) != (size_t)sz) { wii_modules_free(b); b = NULL; }
    fclose(f);
    *n = (uint32_t)sz;
    return b;
}

static int fail(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_err, sizeof g_err, fmt, ap);
    va_end(ap);
    wii_modules_close();
    return 0;
}

/* modules.toml as rel_prelink writes it: [[module]] blocks of `key = value`, [[module.section]] blocks ignored. */
int wii_modules_open(const char* dir)
{
    char path[1024], line[512];
    FILE* f;
    unsigned ln = 0, i;
    int in_module = 0;
    wii_modules_close();
    g_err[0] = 0;
    snprintf(path, sizeof path, "%s/modules.toml", dir);
    if (!(f = fopen(path, "r"))) return fail("%s: cannot open", path);
    while (fgets(line, sizeof line, f)) {
        char *k = line, *v, *e;
        Module* m;
        ln++;
        while (*k == ' ' || *k == '\t') k++;
        if (*k == '#' || *k == '\n' || *k == '\r' || !*k) continue;
        if (!strncmp(k, "[[module]]", 10)) {
            if (g_count == MAX_MODULES) { fclose(f); return fail("%s:%u: more than 16 modules", path, ln); }
            memset(&g_mod[g_count], 0, sizeof g_mod[0]);
            g_mod[g_count].info.id = 0xFFFFFFFFu;
            g_count++;
            in_module = 1;
            continue;
        }
        if (*k == '[') { in_module = !strncmp(k, "[[module]]", 10); continue; }
        if (!in_module) continue;
        if (!(v = strchr(k, '='))) { fclose(f); return fail("%s:%u: expected key = value", path, ln); }
        e = v;
        while (e > k && (e[-1] == ' ' || e[-1] == '\t')) e--;
        *e = 0;
        v++;
        while (*v == ' ' || *v == '\t') v++;
        m = &g_mod[g_count - 1];
        if (!strcmp(k, "image") || !strcmp(k, "source")) {
            char* q;
            if (*v != '"' || !(q = strchr(v + 1, '"'))) { fclose(f); return fail("%s:%u: %s needs a quoted string", path, ln, k); }
            *q = 0;
            if (!strcmp(k, "image")) {
                if (strlen(v + 1) >= sizeof m->image_name || strchr(v + 1, '/')) { fclose(f); return fail("%s:%u: bad image name %s", path, ln, v + 1); }
                strcpy(m->image_name, v + 1);
            }
        } else {
            char* end;
            unsigned long x = strtoul(v, &end, 0);
            uint32_t* dst = NULL;
            if (end == v) { fclose(f); return fail("%s:%u: %s is not a number", path, ln, k); }
            if (!strcmp(k, "id")) dst = &m->info.id;
            else if (!strcmp(k, "load_address")) dst = &m->info.load_address;
            else if (!strcmp(k, "image_size")) dst = &m->info.image_size;
            else if (!strcmp(k, "bss_address")) dst = &m->info.bss_address;
            else if (!strcmp(k, "bss_size")) dst = &m->info.bss_size;
            else if (!strcmp(k, "prolog")) dst = &m->info.prolog;
            else if (!strcmp(k, "epilog")) dst = &m->info.epilog;
            else if (!strcmp(k, "unresolved")) dst = &m->info.unresolved;
            if (dst) *dst = (uint32_t)x;
        }
    }
    fclose(f);
    if (!g_count) return fail("%s: no [[module]]", path);
    for (i = 0; i < g_count; i++) {
        Module* m = &g_mod[i];
        uint32_t n, j;
        WiiRelError re;
        char what[64];
        snprintf(what, sizeof what, "module %u", m->info.id);
        if (m->info.id == 0xFFFFFFFFu || !m->image_name[0] || !m->info.load_address)
            return fail("%s: a [[module]] lacks id, image or load_address", path);
        for (j = 0; j < i; j++) if (g_mod[j].info.id == m->info.id) return fail("%s: %s listed twice", path, what);
        snprintf(path, sizeof path, "%s/%u.rel", dir, m->info.id);
        if (!(m->rel = slurp(path, &m->info.rel_size))) return fail("%s: cannot read", path);
        if ((re = wii_rel_parse(m->rel, m->info.rel_size, &m->parsed)))
            return fail("%s: %s", path, wii_rel_error_string(re));
        if (m->parsed.id != m->info.id) return fail("%s: module id in the file differs from modules.toml", path);
        snprintf(path, sizeof path, "%s/%s", dir, m->image_name);
        if (!(m->image = slurp(path, &n))) return fail("%s: cannot read", path);
        if (n != m->info.image_size) return fail("%s: size differs from image_size in modules.toml", path);
    }
    return 1;
}

static int guest_ok(uint32_t a, uint32_t n) { return n == 0 || wii_translate(a, n) != NULL; }

const char* wii_modules_link(uint32_t hdr, uint32_t bss, int fixed)
{
    Module* m;
    const WiiRel* r;
    uint32_t id, addr[WII_REL_MAX_SECTIONS], i, sect_tab, tail, nbss = 0, imp, imp_end;
    const uint8_t* g;
    if (!guest_ok(hdr, 0x4C)) { snprintf(g_err, sizeof g_err, "OSLink: module header 0x%08X is not guest RAM", hdr); return g_err; }
    id = wii_load_u32(hdr);
    if (!(m = find(id))) {
        snprintf(g_err, sizeof g_err, "OSLink: module %u (header 0x%08X) is not in modules.toml: prelink and recompile it", id, hdr);
        return g_err;
    }
    r = &m->parsed;
    if (m->info.linked) { snprintf(g_err, sizeof g_err, "OSLink: module %u linked a second time (no OSUnlink between)", id); return g_err; }
    if (!(g = wii_translate(hdr, m->info.rel_size))) {
        snprintf(g_err, sizeof g_err, "OSLink: module %u buffer 0x%08X+0x%X is not guest RAM", id, hdr, m->info.rel_size);
        return g_err;
    }
    for (i = 0; i < m->info.rel_size; i++) if (g[i] != m->rel[i]) break;
    if (i < m->info.rel_size) {
        snprintf(g_err, sizeof g_err, "OSLink: module %u: the game's buffer differs from %u.rel at offset 0x%X (game 0x%02X, ours 0x%02X): "
                 "not the module that was recompiled", id, id, i, g[i], m->rel[i]);
        return g_err;
    }
    if (r->version < 1 || r->version > 3) { snprintf(g_err, sizeof g_err, "OSLink: module %u has REL version %u", id, r->version); return g_err; }
    for (i = 0; i < r->num_sections; i++) if (r->sections[i].bss) nbss++;
    if (nbss > 1) { snprintf(g_err, sizeof g_err, "OSLink: module %u has %u bss sections (OSLink keeps one index)", id, nbss); return g_err; }
    if (!guest_ok(bss, r->bss_size)) { snprintf(g_err, sizeof g_err, "OSLink: module %u bss buffer 0x%08X+0x%X is not guest RAM", id, bss, r->bss_size); return g_err; }
    if (!wii_rel_install(m->image, m->info.image_size, m->info.load_address, m->info.bss_address, m->info.bss_size)) {
        snprintf(g_err, sizeof g_err, "OSLink: module %u: 0x%08X+0x%X or bss 0x%08X+0x%X is not guest RAM", id,
                 m->info.load_address, m->info.image_size, m->info.bss_address, m->info.bss_size);
        return g_err;
    }
    wii_rel_layout(r, m->info.load_address, m->info.bss_address, addr);

    /* the header, as OSLink leaves it, with module RAM addresses */
    wii_store_u8(hdr + 51, 0);
    tail = wii_load_u32(WII_MODULE_QUEUE_TAIL);
    if (tail) wii_store_u32(tail + 4, hdr); else wii_store_u32(WII_MODULE_QUEUE_HEAD, hdr);
    wii_store_u32(hdr + 8, tail);
    wii_store_u32(hdr + 4, 0);
    wii_store_u32(WII_MODULE_QUEUE_TAIL, hdr);
    sect_tab = hdr + r->section_info_offset;
    wii_store_u32(hdr + 16, sect_tab);
    wii_store_u32(hdr + 36, hdr + r->rel_offset);
    wii_store_u32(hdr + 40, hdr + r->imp_offset);
    if (r->version >= 3) wii_store_u32(hdr + 72, hdr + r->fix_size);
    for (i = 0; i < r->num_sections; i++) {
        const uint32_t e = sect_tab + 8 * i, raw = wii_load_u32(e);
        if (raw) wii_store_u32(e, addr[i] | (raw & 1u));
        else if (r->sections[i].bss) { wii_store_u32(e, addr[i]); wii_store_u8(hdr + 51, (uint8_t)i); }
    }
    imp = hdr + r->imp_offset;
    imp_end = imp + r->imp_size;
    for (; imp < imp_end; imp += 8) wii_store_u32(imp + 4, wii_load_u32(imp + 4) + hdr);
    if (r->prolog_section)     wii_store_u32(hdr + 52, (addr[r->prolog_section] & ~1u) + r->prolog);
    if (r->epilog_section)     wii_store_u32(hdr + 56, (addr[r->epilog_section] & ~1u) + r->epilog);
    if (r->unresolved_section) wii_store_u32(hdr + 60, (addr[r->unresolved_section] & ~1u) + r->unresolved);
    if (wii_load_u32(WII_MODULE_STRING_TABLE)) wii_store_u32(hdr + 20, wii_load_u32(hdr + 20) + wii_load_u32(WII_MODULE_STRING_TABLE));
    if (fixed) {
        for (imp = hdr + r->imp_offset; imp < imp_end; imp += 8) {
            const uint32_t mid = wii_load_u32(imp);
            if (mid == 0 || mid == id) { wii_store_u32(hdr + 44, imp - (hdr + r->imp_offset)); break; }
        }
    }
    if (r->bss_size) memset(wii_translate(bss, r->bss_size), 0, r->bss_size);

    /* what the recompiled code was built from must agree with what the header now says */
    if ((r->prolog_section && wii_load_u32(hdr + 52) != m->info.prolog) ||
        (r->epilog_section && wii_load_u32(hdr + 56) != m->info.epilog) ||
        (r->unresolved_section && wii_load_u32(hdr + 60) != m->info.unresolved)) {
        snprintf(g_err, sizeof g_err, "OSLink: module %u prolog/epilog/unresolved 0x%08X/0x%08X/0x%08X differ from modules.toml", id,
                 wii_load_u32(hdr + 52), wii_load_u32(hdr + 56), wii_load_u32(hdr + 60));
        return g_err;
    }
    m->info.linked = 1;
    return NULL;
}
