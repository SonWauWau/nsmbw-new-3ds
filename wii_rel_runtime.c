/* Runtime half of the REL strategy: put a prelinked image (from rel_prelink) at its fixed guest
 * address and clear its bss. Call it from your override of the game's module loader instead of OSLink,
 * then call the module's prolog (address in modules.toml) through wii_func_lookup. */
#include "wii_mem.h"
#include "wii_rel.h"
#include <string.h>

int wii_rel_install(const uint8_t* image, uint32_t size, uint32_t load_addr, uint32_t bss_addr, uint32_t bss_size)
{
    uint8_t* dst = size ? wii_translate(load_addr, size) : NULL;
    uint8_t* bss = bss_size ? wii_translate(bss_addr, bss_size) : NULL;
    if ((size && !dst) || (bss_size && !bss)) return 0;
    if (size) memcpy(dst, image, size);
    if (bss_size) memset(bss, 0, bss_size);
    return 1;
}
