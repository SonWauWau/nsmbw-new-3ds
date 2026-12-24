/* call_order.h - records the calls and returns of the recompiled functions (host builds for tools/func_order.py; 2026-12-23).
 * Build:  PPC=ppc_opt OPT=-O1 TRACE=0 EXTRA="-DWII_PS_FAST_MADD -DWII_FLAT_RAM -DWII_CALL_ORDER -include tools/call_order.h" B=build/launcher_ord ./build_launcher.sh
 * Run:    WII_ORDER="FILE FROM LEN STEP": of every STEP retraces from FROM on one is recorded, LEN in all.
 * FILE: 32-bit words: a guest address = that function begins, 0 = the innermost one returns, 1 = a retrace.
 * With PPC=the counting copy of tools/branch_hints.py every branch too: 2 + 2 * its number + (1 if taken); read by tools/line_model.cpp. */
#if defined(__cplusplus) && defined(WII_CALL_ORDER) && !defined(CALL_ORDER_H)
#define CALL_ORDER_H
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "ppc_config.h"
#include "ppc_context.h"
#include "wii_irq.h"
struct WiiOrder {
    FILE* f = nullptr; unsigned long long from = 0, len = 0, step = 1, last = 0; bool on = false;
    WiiOrder() { char p[512]; if (const char* e = getenv("WII_ORDER")) if (sscanf(e, "%500s %llu %llu %llu", p, &from, &len, &step) == 4) f = fopen(p, "wb"); }
    ~WiiOrder() { if (f) fclose(f); }
    void put(uint32_t v)
    {
        const unsigned long long r = wii_irq_vi.fired;
        if (r != last) { last = r; const bool was = on; on = r >= from && (r - from) / step < len && (r - from) % step == 0; if (on || was) { const uint32_t one = 1; fwrite(&one, 4, 1, f); } }
        if (on) fwrite(&v, 4, 1, f);
    }
};
inline WiiOrder wii_order;
inline uint32_t wii_order_addr(const char* n) { const char* p = n; while (*p) p++; return p - n >= 8 ? (uint32_t)strtoul(p - 8, nullptr, 16) : 0; }
struct WiiOrderFrame { explicit WiiOrderFrame(uint32_t a) { if (wii_order.f) wii_order.put(a); } ~WiiOrderFrame() { if (wii_order.f) wii_order.put(0); } };
static inline bool wii_bcount(unsigned i, bool c) { if (wii_order.f) wii_order.put(2 + i * 2 + c); return c; }
#undef PPC_FUNC_PROLOGUE
#define PPC_FUNC_PROLOGUE() ((void)base); static const uint32_t wii_order_me = wii_order_addr(__func__); WiiOrderFrame wii_order_frame(wii_order_me)
#endif
