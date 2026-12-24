/*
 * wii_validate.h - compare recompiled code against Dolphin.
 *
 * Two tools share this header:
 *   1. Function snapshots: capture registers + a MEM1/MEM2 dump in Dolphin at a function's entry and
 *      again at its return, run the recompiled function from the entry state, diff against the exit.
 *   2. memdiff: diff two whole memory dumps (e.g. Dolphin vs. ours at the same frame), grouped into
 *      ranges and labelled with symbols from a Dolphin/CodeWarrior .map.
 *
 * Snapshot file (text, '#' comments, any subset of keys; on the exit snapshot only listed registers are checked):
 *   pc 0x80012340
 *   r3 0x80456780                  GPRs r0-r31
 *   f1 3FF8000000000000 0          FPR as ps0 ps1: 16 hex digits = raw double bits, otherwise a decimal number
 *   cr 0x22000000   xer 0x20000000   lr 0x80012400   ctr 0   msr 0x2032   gqr2 0x00040004
 *   mem1 mem1_entry.raw            Dolphin MEM1 dump (relative to the snapshot file); mem2 likewise
 *   ignore 0x80400000 0x80410000   skip this half-open range when comparing memory (stack, timers, ...)
 *
 * Needs XenonRecomp's register names with every *_as_local optimisation off.
 */
#pragma once
#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

extern "C" {
#include "wii_hle.h"
#include "wii_mem.h"
}

struct WiiRange { uint32_t start, end; };

struct WiiSnapshot
{
    bool has_pc = false; uint32_t pc = 0;
    bool has_r[32] = {}; uint32_t r[32] = {};
    bool has_f[32] = {}; uint64_t ps0[32] = {}, ps1[32] = {};
    bool has_cr = false, has_xer = false, has_lr = false, has_ctr = false, has_msr = false;
    uint32_t cr = 0, xer = 0, lr = 0, ctr = 0, msr = 0;
    bool has_gqr[8] = {}; uint32_t gqr[8] = {};
    std::string mem1, mem2;
    std::vector<WiiRange> ignore;
};

inline bool wii_parse_u32(const std::string& s, uint32_t& out)
{
    char* end = nullptr;
    unsigned long v = strtoul(s.c_str(), &end, 0);
    if (s.empty() || *end || v > 0xFFFFFFFFul) return false;
    out = (uint32_t)v;
    return true;
}

inline bool wii_parse_fpr(const std::string& s, uint64_t& out)
{
    bool hex = s.size() == 16 && s.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
    if (hex) { out = strtoull(s.c_str(), nullptr, 16); return true; }
    char* end = nullptr;
    double d = strtod(s.c_str(), &end);
    if (s.empty() || *end) return false;
    memcpy(&out, &d, 8);
    return true;
}

inline bool wii_snapshot_load(const std::string& path, WiiSnapshot& s, std::string& err)
{
    std::ifstream f(path);
    if (!f) { err = "cannot read " + path; return false; }
    const std::string dir = path.substr(0, path.find_last_of("/\\") + 1);
    std::string line;
    int lineno = 0;
    while (std::getline(f, line))
    {
        lineno++;
        if (auto h = line.find('#'); h != std::string::npos) line.resize(h);
        std::istringstream in(line);
        std::string k, a, b;
        if (!(in >> k)) continue;
        in >> a >> b;
        auto bad = [&] { err = path + ":" + std::to_string(lineno) + ": cannot parse '" + line + "'"; return false; };
        uint32_t v = 0, w = 0;
        if (k.size() >= 2 && k[0] == 'r' && isdigit((unsigned char)k[1]))
        {
            int n = atoi(k.c_str() + 1);
            if (n < 0 || n > 31 || !wii_parse_u32(a, v)) return bad();
            s.has_r[n] = true; s.r[n] = v;
        }
        else if (k.size() >= 2 && k[0] == 'f' && isdigit((unsigned char)k[1]))
        {
            int n = atoi(k.c_str() + 1);
            if (n < 0 || n > 31 || !wii_parse_fpr(a, s.ps0[n]) || !wii_parse_fpr(b.empty() ? a : b, s.ps1[n])) return bad();
            s.has_f[n] = true;
        }
        else if (k.rfind("gqr", 0) == 0)
        {
            int n = atoi(k.c_str() + 3);
            if (n < 0 || n > 7 || !wii_parse_u32(a, v)) return bad();
            s.has_gqr[n] = true; s.gqr[n] = v;
        }
        else if (k == "pc")  { if (!wii_parse_u32(a, s.pc)) return bad(); s.has_pc = true; }
        else if (k == "cr")  { if (!wii_parse_u32(a, s.cr)) return bad(); s.has_cr = true; }
        else if (k == "xer") { if (!wii_parse_u32(a, s.xer)) return bad(); s.has_xer = true; }
        else if (k == "lr")  { if (!wii_parse_u32(a, s.lr)) return bad(); s.has_lr = true; }
        else if (k == "ctr") { if (!wii_parse_u32(a, s.ctr)) return bad(); s.has_ctr = true; }
        else if (k == "msr") { if (!wii_parse_u32(a, s.msr)) return bad(); s.has_msr = true; }
        else if (k == "mem1") s.mem1 = dir + a;
        else if (k == "mem2") s.mem2 = dir + a;
        else if (k == "ignore") { if (!wii_parse_u32(a, v) || !wii_parse_u32(b, w) || w <= v) return bad(); s.ignore.push_back({v, w}); }
        else return bad();
    }
    return true;
}

inline std::vector<uint8_t> wii_read_file(const std::string& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// ---------------------------------------------------------------- symbols + memdiff
struct WiiSymbol { uint32_t addr, size; std::string name; };

// Dolphin "Save Symbol Map" / CodeWarrior: "80004000 00000034 80004000 4 name"; also "addr size name".
inline std::vector<WiiSymbol> wii_load_symbols(const std::string& path)
{
    std::vector<WiiSymbol> out;
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line))
    {
        unsigned a, sz, va; int al; char name[512];
        if (sscanf(line.c_str(), "%x %x %x %d %511s", &a, &sz, &va, &al, name) == 5) out.push_back({va, sz, name});
        else if (sscanf(line.c_str(), "%x %x %511s", &a, &sz, name) == 3) out.push_back({a, sz, name});
    }
    std::sort(out.begin(), out.end(), [](const WiiSymbol& x, const WiiSymbol& y) { return x.addr < y.addr; });
    return out;
}

inline std::string wii_symbolize(const std::vector<WiiSymbol>& syms, uint32_t addr)
{
    auto it = std::upper_bound(syms.begin(), syms.end(), addr, [](uint32_t a, const WiiSymbol& s) { return a < s.addr; });
    if (it == syms.begin()) return "";
    --it;
    if (addr - it->addr >= (it->size ? it->size : 1)) return "";
    char buf[600];
    snprintf(buf, sizeof(buf), " in %s+0x%X", it->name.c_str(), addr - it->addr);
    return buf;
}

struct WiiDiffRange { uint32_t start, end; };

// Differing bytes grouped into ranges (gaps up to `gap` bytes are merged). Ignored ranges are skipped.
inline std::vector<WiiDiffRange> wii_memdiff(const uint8_t* want, const uint8_t* got, size_t n, uint32_t base,
                                             const std::vector<WiiRange>& ignore, uint32_t gap = 16)
{
    std::vector<WiiDiffRange> out;
    auto ignored = [&](uint32_t a) { for (const WiiRange& r : ignore) if (a >= r.start && a < r.end) return true; return false; };
    for (size_t i = 0; i < n; i++)
    {
        if (want[i] == got[i]) continue;
        // skip equal 8-byte runs quickly is not needed for correctness; dumps are only tens of MB
        uint32_t a = base + (uint32_t)i;
        if (ignored(a)) continue;
        if (!out.empty() && a - out.back().end <= gap) out.back().end = a + 1;
        else out.push_back({a, a + 1});
    }
    return out;
}

inline std::string wii_memdiff_report(const std::vector<WiiDiffRange>& d, const uint8_t* want, const uint8_t* got, uint32_t base,
                                      const std::vector<WiiSymbol>& syms, const char* wname, const char* gname, size_t max_lines = 40)
{
    std::string rep;
    char buf[1024];
    size_t spanned = 0, differing = 0;
    for (const auto& r : d)
    {
        spanned += r.end - r.start;
        for (uint32_t a = r.start; a < r.end; a++) differing += want[a - base] != got[a - base];
    }
    snprintf(buf, sizeof(buf), "memory: %zu differing range(s), %zu differing bytes (%zu spanned)\n", d.size(), differing, spanned);
    rep += buf;
    std::vector<WiiDiffRange> order = d;
    std::stable_sort(order.begin(), order.end(), [](const WiiDiffRange& x, const WiiDiffRange& y) { return x.end - x.start > y.end - y.start; });
    for (size_t k = 0; k < order.size() && k < max_lines; k++)
    {
        const WiiDiffRange& r = order[k];
        std::string w, g;
        for (uint32_t a = r.start; a < r.end && a < r.start + 8; a++)
        {
            snprintf(buf, sizeof(buf), "%02X", want[a - base]); w += buf;
            snprintf(buf, sizeof(buf), "%02X", got[a - base]); g += buf;
        }
        snprintf(buf, sizeof(buf), "  0x%08X-0x%08X (%u bytes)%s  %s=%s%s %s=%s%s\n", r.start, r.end, r.end - r.start,
                 wii_symbolize(syms, r.start).c_str(), wname, w.c_str(), r.end - r.start > 8 ? ".." : "", gname, g.c_str(),
                 r.end - r.start > 8 ? ".." : "");
        rep += buf;
    }
    if (order.size() > max_lines) { snprintf(buf, sizeof(buf), "  ... %zu more\n", order.size() - max_lines); rep += buf; }
    return rep;
}

// ---------------------------------------------------------------- context <-> snapshot
#define WII_X4(m, b) m(b##0) m(b##1) m(b##2) m(b##3)
#define WII_GPRS(m) m(0) m(1) m(2) m(3) m(4) m(5) m(6) m(7) m(8) m(9) m(10) m(11) m(12) m(13) m(14) m(15) \
                    m(16) m(17) m(18) m(19) m(20) m(21) m(22) m(23) m(24) m(25) m(26) m(27) m(28) m(29) m(30) m(31)

template <class Ctx> uint32_t* wii_ctx_gpr(Ctx& c, int n)
{
    switch (n) {
#define WII_CASE(i) case i: return &c.r##i.u32;
    WII_GPRS(WII_CASE)
#undef WII_CASE
    }
    return nullptr;
}
template <class Ctx> auto* wii_ctx_fpr(Ctx& c, int n)
{
    switch (n) {
#define WII_CASE(i) case i: return &c.f##i;
    WII_GPRS(WII_CASE)
#undef WII_CASE
    }
    return &c.f0;
}
template <class Ctx> auto* wii_ctx_cr(Ctx& c, int n)
{
    switch (n) { case 0: return &c.cr0; case 1: return &c.cr1; case 2: return &c.cr2; case 3: return &c.cr3;
                 case 4: return &c.cr4; case 5: return &c.cr5; case 6: return &c.cr6; default: return &c.cr7; }
}

inline double wii_u64_to_double(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
inline uint64_t wii_double_to_u64(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }

// Loads registers + memory dumps of an entry snapshot into ctx / guest memory.
template <class Ctx> bool wii_snapshot_apply(const WiiSnapshot& s, Ctx& ctx, std::string& err)
{
    for (int i = 0; i < 32; i++) if (s.has_r[i]) *wii_ctx_gpr(ctx, i) = s.r[i];
    for (int i = 0; i < 32; i++) if (s.has_f[i]) { auto* f = wii_ctx_fpr(ctx, i); f->ps0 = wii_u64_to_double(s.ps0[i]); f->ps1 = wii_u64_to_double(s.ps1[i]); }
    if (s.has_cr)
        for (int i = 0; i < 8; i++)
        {
            uint32_t nib = (s.cr >> (28 - 4 * i)) & 0xF;
            auto* c = wii_ctx_cr(ctx, i);
            c->lt = (nib >> 3) & 1; c->gt = (nib >> 2) & 1; c->eq = (nib >> 1) & 1; c->so = nib & 1;
        }
    if (s.has_xer) { ctx.xer.so = (s.xer >> 31) & 1; ctx.xer.ov = (s.xer >> 30) & 1; ctx.xer.ca = (s.xer >> 29) & 1; }
    if (s.has_lr) ctx.lr = s.lr;
    if (s.has_ctr) ctx.ctr.u32 = s.ctr;
    if (s.has_msr) wii_msr = s.msr;
    for (int i = 0; i < 8; i++) if (s.has_gqr[i]) ctx.gqr[i] = s.gqr[i];
    for (auto [file, dst, cap] : { std::make_tuple(s.mem1, wii_mem1, (size_t)WII_MEM1_SIZE), std::make_tuple(s.mem2, wii_mem2, (size_t)WII_MEM2_SIZE) })
    {
        if (file.empty()) continue;
        std::vector<uint8_t> b = wii_read_file(file);
        if (b.empty()) { err = "cannot read " + file; return false; }
        if (b.size() > cap) { err = file + " is larger than the memory region"; return false; }
        memcpy(dst, b.data(), b.size());
    }
    return true;
}

// Compares ctx / guest memory against an exit snapshot. Returns the number of mismatches, appends a report.
template <class Ctx> int wii_snapshot_compare(const WiiSnapshot& s, Ctx& ctx, const std::vector<WiiSymbol>& syms, std::string& rep)
{
    int bad = 0;
    char buf[256];
    for (int i = 0; i < 32; i++)
        if (s.has_r[i] && *wii_ctx_gpr(ctx, i) != s.r[i])
        { snprintf(buf, sizeof(buf), "r%d: dolphin 0x%08X, recompiled 0x%08X\n", i, s.r[i], *wii_ctx_gpr(ctx, i)); rep += buf; bad++; }
    for (int i = 0; i < 32; i++)
    {
        if (!s.has_f[i]) continue;
        auto* f = wii_ctx_fpr(ctx, i);
        uint64_t g0 = wii_double_to_u64(f->ps0), g1 = wii_double_to_u64(f->ps1);
        if (g0 != s.ps0[i] || g1 != s.ps1[i])
        {
            snprintf(buf, sizeof(buf), "f%d: dolphin %016" PRIX64 " %016" PRIX64 " (%g, %g), recompiled %016" PRIX64 " %016" PRIX64 " (%g, %g)\n", i,
                     s.ps0[i], s.ps1[i], wii_u64_to_double(s.ps0[i]), wii_u64_to_double(s.ps1[i]), g0, g1, f->ps0, f->ps1);
            rep += buf; bad++;
        }
    }
    if (s.has_cr)
    {
        uint32_t got = 0;
        for (int i = 0; i < 8; i++)
        {
            auto* c = wii_ctx_cr(ctx, i);
            got |= (uint32_t)((c->lt << 3) | (c->gt << 2) | (c->eq << 1) | c->so) << (28 - 4 * i);
        }
        if (got != s.cr) { snprintf(buf, sizeof(buf), "cr: dolphin 0x%08X, recompiled 0x%08X\n", s.cr, got); rep += buf; bad++; }
    }
    if (s.has_xer)
    {
        uint32_t got = ((uint32_t)ctx.xer.so << 31) | ((uint32_t)ctx.xer.ov << 30) | ((uint32_t)ctx.xer.ca << 29);
        if ((s.xer & 0xE0000000u) != got) { snprintf(buf, sizeof(buf), "xer: dolphin 0x%08X, recompiled 0x%08X (SO/OV/CA only)\n", s.xer, got); rep += buf; bad++; }
    }
    if (s.has_lr && (uint32_t)ctx.lr != s.lr) { snprintf(buf, sizeof(buf), "lr: dolphin 0x%08X, recompiled 0x%08X\n", s.lr, (uint32_t)ctx.lr); rep += buf; bad++; }
    if (s.has_ctr && ctx.ctr.u32 != s.ctr) { snprintf(buf, sizeof(buf), "ctr: dolphin 0x%08X, recompiled 0x%08X\n", s.ctr, ctx.ctr.u32); rep += buf; bad++; }
    if (s.has_msr && wii_msr != s.msr) { snprintf(buf, sizeof(buf), "msr: dolphin 0x%08X, recompiled 0x%08X\n", s.msr, wii_msr); rep += buf; bad++; }
    for (int i = 0; i < 8; i++)
        if (s.has_gqr[i] && ctx.gqr[i] != s.gqr[i]) { snprintf(buf, sizeof(buf), "gqr%d: dolphin 0x%08X, recompiled 0x%08X\n", i, s.gqr[i], ctx.gqr[i]); rep += buf; bad++; }
    for (auto [file, mem, base] : { std::make_tuple(s.mem1, wii_mem1, 0x80000000u), std::make_tuple(s.mem2, wii_mem2, 0x90000000u) })
    {
        if (file.empty()) continue;
        std::vector<uint8_t> want = wii_read_file(file);
        if (want.empty()) { rep += "cannot read " + file + "\n"; bad++; continue; }
        auto d = wii_memdiff(want.data(), mem, want.size(), base, s.ignore);
        if (!d.empty()) { rep += wii_memdiff_report(d, want.data(), mem, base, syms, "dolphin", "recompiled"); bad += (int)d.size(); }
    }
    return bad;
}
