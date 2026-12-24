/*
 * wii_funcs.h - guest address -> recompiled host function, for indirect calls (bctr/bctrl).
 *
 * XenonRecomp's PPC_LOOKUP_FUNC reads a pointer table placed inside the 4 GB guest mapping.
 * That cannot exist on a 32-bit host, so this keeps a sorted table on the host side
 * (8 bytes per function on 3DS) plus a small direct-mapped cache.
 * Prelinked RELs are recompiled together with the DOL, so their functions are in the same table.
 * Not thread-safe for concurrent first lookups from several host threads (the cache is unlocked).
 */
#ifndef WII_FUNCS_H
#define WII_FUNCS_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Copies and sorts. Duplicate guest addresses: the last one wins. Returns 0 on allocation failure. */
int   wii_funcs_init(const uint32_t* guest, void* const* host, size_t count);
void* wii_func_lookup(uint32_t guest);         /* never returns NULL: calls the missing hook instead */
void* wii_func_find(uint32_t guest);           /* NULL when unknown, no hook */
size_t wii_funcs_count(void);

/* Called for an unknown target. Default prints the address and aborts. A hook that returns must
 * return a usable host function (e.g. a stub that logs and returns). */
typedef void* (*wii_func_missing_fn)(uint32_t guest);
extern wii_func_missing_fn wii_func_missing_hook;

#ifdef __cplusplus
}

/* Build from XenonRecomp's generated PPCFuncMappings[] (terminated by a null host pointer). */
template <class Mapping>
inline int wii_funcs_init_from_mappings(const Mapping* m)
{
    size_t n = 0;
    while (m[n].host) n++;
    uint32_t* g = new uint32_t[n ? n : 1];
    void** h = new void*[n ? n : 1];
    for (size_t i = 0; i < n; i++) { g[i] = (uint32_t)m[i].guest; h[i] = (void*)m[i].host; }
    int ok = wii_funcs_init(g, h, n);
    delete[] g; delete[] h;
    return ok;
}
#endif

/* Replaces XenonRecomp's version (ppc_context.h guards it with #ifndef). */
#define PPC_CALL_INDIRECT_FUNC(x) ((PPCFunc*)wii_func_lookup((uint32_t)(x)))(ctx, base)

#endif
