#include "ppc_config.h"
#include "ppc_context.h"
#include "wii_threads.h"
#include "wii_mem.h"
#include "wii_hle.h"
#include "wii_funcs.h"
#include "wii_ctxreg.h"
#include "wii_trace.h"

#include "wii_fiber.h"
#include "wii_prof.h"
#include "wii_sampler.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace {

#if !defined(WII_FIBER_UCONTEXT)
/* real memory, committed up front (threads and own-switch fibers). Measured need (HANDOFF, 2026-12-12): deepest chain through 1-1 = 1.8 KB
   of ARM frames, bound 75 KB; 256 KB leaves room for HLE frames and printf. */
constexpr size_t kStack = (size_t)256 << 10;
#else
constexpr size_t kStack = (size_t)64 << 20;   /* ucontext: mmap'd, committed lazily */
#endif
#ifdef __3DS__
static_assert(kStack <= ((size_t)1 << 20), "3DS: ~14 MB of heap for everything, 8 guest threads");
#endif

struct Fiber {
    WiiFiber* hf = nullptr;                // host fiber (wii_fiber.h); the boot one gets wii_fiber_self()
    PPCContext regs;                       // guest registers while switched out
    std::vector<const char*> trace;        // this fiber's guest call stack (wii_trace)
    unsigned trace_depth = 0;
    uint32_t osctx = 0;                    // OSContext it is bound to (0 = none yet)
    uint32_t saved_r1 = 0, saved_srr0 = 0; // what OSSaveContext wrote, to detect re-initialised contexts
    bool valid = false;                    // bound by an OSSaveContext and not re-initialised since
    uint8_t* base = nullptr;
    PPCContext* live = nullptr;            // the ctx object this fiber's host frames use
};

Fiber g_boot;                              // the host thread that called _xstart
Fiber* g_cur = &g_boot;
Fiber* g_starting = nullptr;
std::unordered_map<uint32_t, Fiber*> g_by_ctx;
std::vector<Fiber*> g_all;                 // every fiber created (not the boot one), in creation order
unsigned g_fibers = 1;
unsigned long long g_switches;

void default_fatal(const char* why, uint32_t osctx)
{
    std::fprintf(stderr, "wii_threads: %s (OSContext 0x%08X)\n", why, (unsigned)osctx);
    std::abort();
}

uint32_t pack_cr(const PPCContext& c)
{
    const PPCCRRegister* f[8] = {&c.cr0, &c.cr1, &c.cr2, &c.cr3, &c.cr4, &c.cr5, &c.cr6, &c.cr7};
    uint32_t v = 0;
    for (int i = 0; i < 8; i++)
        v |= (uint32_t)((f[i]->lt << 3) | (f[i]->gt << 2) | (f[i]->eq << 1) | f[i]->so) << (28 - 4 * i);
    return v;
}

void unpack_cr(PPCContext& c, uint32_t v)
{
    PPCCRRegister* f[8] = {&c.cr0, &c.cr1, &c.cr2, &c.cr3, &c.cr4, &c.cr5, &c.cr6, &c.cr7};
    for (int i = 0; i < 8; i++) {
        uint32_t n = (v >> (28 - 4 * i)) & 15;
        f[i]->lt = (n >> 3) & 1; f[i]->gt = (n >> 2) & 1; f[i]->eq = (n >> 1) & 1; f[i]->so = n & 1;
    }
}

PPCRegister* gpr(PPCContext& c, int i)
{
    PPCRegister* r[32] = {&c.r0, &c.r1, &c.r2, &c.r3, &c.r4, &c.r5, &c.r6, &c.r7, &c.r8, &c.r9, &c.r10,
        &c.r11, &c.r12, &c.r13, &c.r14, &c.r15, &c.r16, &c.r17, &c.r18, &c.r19, &c.r20, &c.r21, &c.r22,
        &c.r23, &c.r24, &c.r25, &c.r26, &c.r27, &c.r28, &c.r29, &c.r30, &c.r31};
    return r[i];
}

void save_trace(Fiber* f)
{
    f->trace_depth = wii_trace_depth;
    unsigned n = wii_trace_depth < WII_TRACE_MAX ? wii_trace_depth : WII_TRACE_MAX;
    f->trace.assign(wii_trace_names, wii_trace_names + n);
}

void load_trace(Fiber* f)
{
    std::copy(f->trace.begin(), f->trace.end(), wii_trace_names);
    wii_trace_depth = f->trace_depth;
}

/* Leaves `from` (registers + trace saved) and runs `to`; returns when `from` is resumed. */
void switch_to(PPCContext& ctx, Fiber* from, Fiber* to)
{
    from->live = &ctx;
    from->regs = ctx;
    save_trace(from);
    g_cur = to;
    wii_sampler_ctx = to->live;            /* wii_sampler.h: the registers the next fiber runs on */
    g_switches++;
    if (!from->hf) from->hf = wii_fiber_self();   /* only the boot fiber starts without one */
    wii_prof_enter(WII_PROF_SWITCH);       /* left by whichever fiber runs next (here or in fiber_main) */
    wii_fiber_switch(from->hf, to->hf);
    wii_prof_leave();
    wii_prof_thread(from->osctx);
    /* resumed: whoever switched here already set wii_msr from our SRR1 */
    g_cur = from;
    wii_sampler_ctx = &ctx;
    ctx = from->regs;
    load_trace(from);
}

[[noreturn]] void fiber_main()
{
    Fiber* f = g_starting;
    g_starting = nullptr;
    PPCContext& ctx = f->regs;             // fresh registers built by the starter
    /* WII_FIBER_THREADS (3DS): this is a new host thread with the system's default FP control word; the
       copied cache (c.fpscr = cur.fpscr) only names it. Apply it, so rounding / flush-to-zero match the
       creator's (ucontext: same host thread, a no-op). */
    ctx.fpscr.setcsr(ctx.fpscr.csr);
    wii_prof_leave();                      /* the switch that started this fiber */
    wii_prof_thread(f->osctx);
    load_trace(f);
    const uint32_t entry = wii_load_u32(f->osctx + WII_OSCTX_SRR0);
    const uint32_t lr = wii_load_u32(f->osctx + WII_OSCTX_LR);
    wii_call_guest((PPCFunc*)wii_func_lookup(entry), ctx, f->base);
    /* thread function returned: the real start jumps to LR (OSExitThread) with r3 = result */
    wii_call_guest((PPCFunc*)wii_func_lookup(lr), ctx, f->base);
    wii_threads_fatal_hook("thread exit function returned", f->osctx);
    std::abort();
}

void fiber_entry(void*) { fiber_main(); }

Fiber* new_fiber(const PPCContext& cur, uint32_t osctx, uint8_t* base)
{
    Fiber* f = new Fiber;
    f->hf = wii_fiber_create(fiber_entry, nullptr, kStack);
    if (!f->hf) wii_threads_fatal_hook("cannot create a host fiber", osctx);
    g_all.push_back(f);
    f->osctx = osctx;
    f->base = base;

    PPCContext& c = f->regs;
    c = PPCContext{};
    c.fpscr = cur.fpscr;                   // host FP control word (seeded by the launcher)
    f->live = &c;
    for (int i = 0; i < 32; i++) gpr(c, i)->u64 = wii_load_u32(osctx + WII_OSCTX_GPR + 4 * i);
    unpack_cr(c, wii_load_u32(osctx + WII_OSCTX_CR));
    c.lr = wii_load_u32(osctx + WII_OSCTX_LR);
    c.ctr.u64 = wii_load_u32(osctx + WII_OSCTX_CTR);
    uint32_t xer = wii_load_u32(osctx + WII_OSCTX_XER);
    c.xer.so = (xer >> 31) & 1; c.xer.ov = (xer >> 30) & 1; c.xer.ca = (xer >> 29) & 1;
    for (int i = 0; i < 8; i++) c.gqr[i] = wii_load_u32(osctx + WII_OSCTX_GQR + 4 * i);
    g_fibers++;
    return f;
}

} // namespace

void (*wii_threads_fatal_hook)(const char* why, uint32_t osctx) = default_fatal;
unsigned wii_threads_fiber_count(void) { return g_fibers; }
unsigned long long wii_threads_switches(void) { return g_switches; }
unsigned wii_threads_stack_depths(size_t* out, unsigned max)
{
    unsigned n = 0;
    for (Fiber* f : g_all) {
        if (n < max) out[n] = wii_fiber_stack_depth(f->hf);
        n++;
    }
    return n;
}
PPCContext* wii_threads_live_ctx() { return g_cur->live; }

void wii_os_save_context(PPCContext& ctx, uint32_t c)
{
    for (int i = 13; i < 32; i++) wii_store_u32(c + WII_OSCTX_GPR + 4 * i, gpr(ctx, i)->u32);
    for (int i = 1; i < 8; i++) wii_store_u32(c + WII_OSCTX_GQR + 4 * i, ctx.gqr[i]);
    wii_store_u32(c + WII_OSCTX_CR, pack_cr(ctx));
    wii_store_u32(c + WII_OSCTX_LR, (uint32_t)ctx.lr);
    wii_store_u32(c + WII_OSCTX_SRR0, (uint32_t)ctx.lr);
    wii_store_u32(c + WII_OSCTX_SRR1, wii_msr);
    wii_store_u32(c + WII_OSCTX_CTR, ctx.ctr.u32);
    wii_store_u32(c + WII_OSCTX_XER, ((uint32_t)ctx.xer.so << 31) | ((uint32_t)ctx.xer.ov << 30) | ((uint32_t)ctx.xer.ca << 29));
    wii_store_u32(c + WII_OSCTX_GPR + 4, ctx.r1.u32);
    wii_store_u32(c + WII_OSCTX_GPR + 8, ctx.r2.u32);
    wii_store_u32(c + WII_OSCTX_GPR + 12, 1);   /* resumed OSSaveContext returns 1 */

    if (g_cur->osctx && g_cur->osctx != c) g_by_ctx.erase(g_cur->osctx);
    auto old = g_by_ctx.find(c);
    if (old != g_by_ctx.end() && old->second != g_cur) old->second->valid = false;   /* stale fiber */
    g_by_ctx[c] = g_cur;
    g_cur->osctx = c;
    g_cur->saved_r1 = ctx.r1.u32;
    g_cur->saved_srr0 = (uint32_t)ctx.lr;
    g_cur->valid = true;
    ctx.r3.u64 = 0;
}

void wii_os_load_context(PPCContext& ctx, uint8_t* base, uint32_t c)
{
    uint16_t state = wii_load_u16(c + WII_OSCTX_STATE);
    if (state & WII_OSCTX_STATE_EXC)
        wii_threads_fatal_hook("OSLoadContext of an exception context (interrupt return) is not supported yet", c);

    auto it = g_by_ctx.find(c);
    Fiber* to = (it != g_by_ctx.end()) ? it->second : nullptr;
    if (to && (!to->valid || wii_load_u32(c + WII_OSCTX_GPR + 4) != to->saved_r1 ||
               wii_load_u32(c + WII_OSCTX_SRR0) != to->saved_srr0))
        to = nullptr;                      /* re-initialised since the save (OSCreateThread): new thread */

    wii_msr = wii_load_u32(c + WII_OSCTX_SRR1);   /* rfi: MSR = SRR1 */
    if (to == g_cur) return;               /* own context: same as OSSaveContext returning 1 */
    if (!to) {
        if (it != g_by_ctx.end()) it->second->valid = false;
        to = new_fiber(ctx, c, base);
        to->trace.clear();
        to->trace_depth = 0;
        g_by_ctx[c] = to;
        to->valid = false;                 /* becomes valid at its first OSSaveContext */
        g_starting = to;
    }
    switch_to(ctx, g_cur, to);
}
