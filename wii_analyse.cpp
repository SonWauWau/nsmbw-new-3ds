// wii_analyse - control-flow helpers for recompiling a Wii DOL (+ prelinked RELs) with XenonRecomp.
//
// usage: wii_analyse main.dol [--modules modules.toml] --switch out_switch.toml --functions out_functions.toml
//
//  * finds CodeWarrior jump tables:   cmplwi rI,K ; bgt/bge default ; lis/addi table ; slwi rS,rI,2 ;
//                                     lwzx rX,table,rS ; mtctr rX ; bctr       (any order of the middle part)
//    (the bound may also be a `bgtlr`; a table base kept in a register far from its use is proven by data flow)
//    and writes them in XenonRecomp's switch_table_file format ([[switch]] base/r/labels).
//  * finds _savegpr_N/_restgpr_N/_savefpr_N/_restfpr_N helpers and writes one function per entry point.
//  * for functions that contain a jump table, suggests boundaries (XenonRecomp's analyser struggles there).
//    These are heuristics: start = prologue before the bctr, end = first blr after the highest label.
#include "wii_dol.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace
{
struct Region { uint32_t addr; std::vector<uint8_t> bytes; };
struct CodeRange { uint32_t addr, size; };

std::vector<Region> g_regions;
std::vector<CodeRange> g_code;

std::optional<uint32_t> rd32(uint32_t a)
{
    for (const Region& r : g_regions)
        if (a >= r.addr && a - r.addr + 4 <= r.bytes.size())
        {
            const uint8_t* p = r.bytes.data() + (a - r.addr);
            return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
        }
    return std::nullopt;
}
const CodeRange* code_at(uint32_t a)
{
    for (const CodeRange& c : g_code)
        if (a >= c.addr && a - c.addr < c.size) return &c;
    return nullptr;
}

unsigned OP(uint32_t i) { return i >> 26; }
unsigned RD(uint32_t i) { return (i >> 21) & 31; }
unsigned RA(uint32_t i) { return (i >> 16) & 31; }
unsigned RB(uint32_t i) { return (i >> 11) & 31; }
unsigned XO10(uint32_t i) { return (i >> 1) & 0x3FF; }
unsigned XO9(uint32_t i) { return (i >> 1) & 0x1FF; }
int32_t SIMM(uint32_t i) { return (int16_t)(i & 0xFFFF); }

const uint32_t BLR = 0x4E800020, BCTR = 0x4E800420, MFLR_R0 = 0x7C0802A6;

bool ends_block(uint32_t i)
{
    if (i == BLR || i == BCTR || i == 0x4C000064 /* rfi */) return true;
    return OP(i) == 18 && !(i & 1);   // b / ba without link
}

// GPR written by an instruction, -1 if none known. Conservative for the integer ops CodeWarrior emits.
int writes_gpr(uint32_t i)
{
    switch (OP(i))
    {
    case 7: case 8: case 12: case 13: case 14: case 15:
    case 32: case 33: case 34: case 35: case 40: case 41: case 42: case 43: case 46:
        return (int)RD(i);
    case 20: case 21: case 23: case 24: case 25: case 26: case 27: case 28: case 29:
        return (int)RA(i);
    case 31:
    {
        switch (XO10(i))
        {
        case 23: case 55: case 87: case 119: case 279: case 311: case 343: case 375: case 534: case 790:
        case 339: case 19: case 371: case 83:
            return (int)RD(i);
        case 28: case 60: case 444: case 124: case 316: case 412: case 476: case 284: case 26: case 922:
        case 954: case 24: case 536: case 792: case 824:
            return (int)RA(i);
        }
        switch (XO9(i))
        {
        case 266: case 10: case 138: case 234: case 202: case 40: case 8: case 136: case 232: case 200:
        case 104: case 235: case 75: case 11: case 491: case 459:
            return (int)RD(i);
        }
        return -1;
    }
    }
    return -1;
}

// Start of the function containing `use`: its stack-frame prologue, `stwu r1,-N(r1)` or the aligned-frame
// form `stwux r1,r1,rX` (e.g. 0x802C2700: clrlwi r11,r1,27; subfic r11,r11,-N; stwux r1,r1,r11).
// The returned address is that instruction; the frame setup before it does not touch callee-saved registers.
std::optional<uint32_t> find_prologue(uint32_t use)
{
    const CodeRange* cr = code_at(use);
    if (!cr) return std::nullopt;
    for (uint32_t a = use - 4; a >= cr->addr && use - a < 0x4000; a -= 4)
    {
        auto w = rd32(a);
        if (!w) return std::nullopt;
        if (OP(*w) == 37 && RD(*w) == 1 && RA(*w) == 1 && SIMM(*w) < 0) return a;
        if (OP(*w) == 31 && XO10(*w) == 183 && RD(*w) == 1 && RA(*w) == 1) return a;
    }
    return std::nullopt;
}

// Value of a callee-saved register that the function loads once with lis/addi far from its use
// (CodeWarrior keeps table bases in r14-r31 across calls, e.g. the printf formatter's switch).
// Scans back from `use` to the function's stwu r1 prologue; accepts only if, in that range, the
// register is written only by lis rS,hi (+ optionally addi rS,rS,lo right after in program order).
std::optional<uint32_t> far_const(unsigned reg, uint32_t use)
{
    const CodeRange* cr = code_at(use);
    if (!cr) return std::nullopt;
    if (reg < 14)
    {
        // Volatile register in a leaf loop (table base set once, then `b` to the loop head): trust it only if
        // from the previous blr to the use (or the last branch back) there is no call and this lis is its only write.
        if (reg < 3) return std::nullopt;
        std::optional<uint32_t> value;
        uint32_t start = use - 4;
        while (start >= cr->addr + 4 && use - start < 0x400 && rd32(start - 4) && *rd32(start - 4) != 0x4E800020) start -= 4;
        // Only code that can run before the use matters: up to the use, or up to the last branch that loops back.
        uint32_t end = use;
        for (uint32_t a = use; a < cr->addr + cr->size && a < use + 0x400; a += 4)
        {
            auto w = rd32(a);
            if (!w || (OP(*w) != 16 && OP(*w) != 18) || (*w & 3)) continue;
            const int32_t d = OP(*w) == 16 ? (int16_t)(*w & 0xFFFC) : ((int32_t)((*w & 0x03FFFFFC) << 6) >> 6);
            if (a + d > start && a + d <= use) end = a + 4;
        }
        for (uint32_t a = start; a < end; a += 4)
        {
            auto w = rd32(a);
            if (!w) return std::nullopt;
            if ((OP(*w) == 18 && (*w & 1)) || *w == 0x4E800421) return std::nullopt;   // bl / bctrl clobber it
            if (writes_gpr(*w) != (int)reg) continue;
            if (value || a >= use || OP(*w) != 15 || RA(*w) != 0) return std::nullopt;
            value = (uint32_t)(SIMM(*w) << 16);
        }
        return value;
    }
    const auto prologue = find_prologue(use);
    if (!prologue) return std::nullopt;
    const uint32_t start = *prologue;
    std::optional<uint32_t> lis_at, addi_at;
    unsigned writes = 0;
    for (uint32_t a = start; a < use; a += 4)
    {
        uint32_t i = *rd32(a);
        if (writes_gpr(i) != (int)reg) continue;
        writes++;
        if (OP(i) == 15 && RA(i) == 0 && !lis_at) lis_at = a;
        else if (OP(i) == 14 && RA(i) == reg && lis_at && !addi_at) addi_at = a;
    }
    if (writes == 1 && lis_at) return (uint32_t)(SIMM(*rd32(*lis_at)) << 16);            // lis alone, low half at the use
    if (writes != 2 || !lis_at || !addi_at) return std::nullopt;
    return (uint32_t)(SIMM(*rd32(*lis_at)) << 16) + (uint32_t)SIMM(*rd32(*addi_at));
}

// labels: what the generated switch gets (padded x4 when the register holds 4*index); base_reg / base_at / base_lo: the
// `addi rT,base_reg,base_lo` at base_at that forms the table address.
struct Switch { uint32_t bctr, table; unsigned reg; std::vector<uint32_t> labels; unsigned base_reg; uint32_t base_at; int32_t base_lo; };

// Relative branch target of b/bc (not absolute, not via LR/CTR), nullopt otherwise.
std::optional<uint32_t> branch_target(uint32_t a, uint32_t i)
{
    if (i & 2) return std::nullopt;
    if (OP(i) == 18) return a + (uint32_t)((int32_t)((i & 0x03FFFFFC) << 6) >> 6);
    if (OP(i) == 16) return a + (uint32_t)(int32_t)(int16_t)(i & 0xFFFC);
    return std::nullopt;
}

// May this instruction change GPR `reg`? writes_gpr plus the update forms (their base register), lmw and the string loads.
bool changes_gpr(uint32_t i, unsigned reg)
{
    if (writes_gpr(i) == (int)reg) return true;
    const unsigned op = OP(i);
    if (op == 46) return RD(i) <= reg;                                                               // lmw rD .. r31
    if ((op >= 33 && op <= 55 && (op & 1) && op != 47) || op == 57 || op == 61) return RA(i) == reg;  // lwzu .. stfdu, psq_lu, psq_stu
    if (op == 4 && ((i >> 1) & 63) >= 38 && ((i >> 1) & 63) <= 39) return RA(i) == reg;              // psq_lux, psq_stux
    if (op == 31)
        switch (XO10(i))
        {
        case 55: case 119: case 183: case 247: case 311: case 375: case 439: case 567: case 631: case 695: case 759:
            return RA(i) == reg;                                                                     // indexed update forms
        case 20: case 595: case 659: return RD(i) == reg;                                            // lwarx, mfsr, mfsrin
        case 533: case 597: return true;                                                             // lswx, lswi: a range
        }
    return false;
}

std::map<uint32_t, std::vector<uint32_t>> g_labels;     // bctr -> labels, for the tables found so far

// Start of a function without a stack frame: behind the nearest blr that no earlier branch jumps over (an early
// `blr` inside the function is jumped over by the branch that skips it, NSMBW 0x80223814), or a frame prologue before that.
std::optional<uint32_t> flow_start(uint32_t use)
{
    const CodeRange* cr = code_at(use);
    if (!cr) return std::nullopt;
    for (uint32_t a = use; a >= cr->addr && use - a < 0x4000; a -= 4)
    {
        const uint32_t w = *rd32(a);
        if (OP(w) == 37 && RD(w) == 1 && RA(w) == 1 && SIMM(w) < 0) return a;
        if (OP(w) == 31 && XO10(w) == 183 && RD(w) == 1 && RA(w) == 1) return a;
        if (a < use && w == BLR)
        {
            uint32_t s = a + 4;
            while (s < use && *rd32(s) == 0) s += 4;                                 // padding between functions
            bool jumped = false;
            for (uint32_t x = a; x >= cr->addr && a - x < 0x1000 && !jumped; x -= 4)
            {
                const uint32_t i = *rd32(x);
                auto t = (i & 1) ? std::nullopt : branch_target(x, i);
                jumped = t && ((*t > s && *t <= use) || (*t == s && OP(i) == 16));   // to s itself: only bc, a `b` is a tail call
                if (x == cr->addr) break;
            }
            if (!jumped) return s;
        }
        if (a == cr->addr) return a;
    }
    return std::nullopt;
}

// Value of `reg` just before `use`, if every path from the function's start brings the same lis [+ addi] value there
// (reaching definitions over the function's control flow). Jump tables count as edges: the ones found so far, and for the
// table in question `cand` its labels once they are known. Code that nothing reaches is taken as a case of every bctr
// whose table is not known (yet); without such a bctr it is dead code. A case that is also reached another way goes
// unnoticed until its table is known, so the caller asks again with the labels, and main() once more with all tables.
std::optional<uint32_t> flow_const(unsigned reg, uint32_t use, uint32_t cand, const std::vector<uint32_t>* labels, int depth = 0)
{
    if (reg == 0 || reg == 1 || reg == 2 || reg == 13 || depth > 3) return std::nullopt;
    const auto st = flow_start(use);
    const CodeRange* cr = code_at(use);
    if (!st || !cr) return std::nullopt;
    const uint32_t start = *st, lim = cr->addr + cr->size;
    uint32_t end = 0, reach = std::max(use, cand);
    if (labels) for (uint32_t l : *labels) reach = std::max(reach, l);
    for (uint32_t a = start; a < lim && a - start < 0x10000; a += 4)
    {
        const uint32_t i = *rd32(a);
        if (auto t = (i & 1) ? std::nullopt : branch_target(a, i); t && *t > a && *t < lim && *t - a < 0x8000) reach = std::max(reach, *t);
        if (auto k = g_labels.find(a); k != g_labels.end()) for (uint32_t l : k->second) if (l < lim && l - start < 0x10000) reach = std::max(reach, l);
        if (ends_block(i) && a >= reach) { end = a + 4; break; }
    }
    if (!end) return std::nullopt;
    std::map<uint32_t, std::vector<uint32_t>> preds;
    std::vector<uint32_t> open;                                                      // bctr without a known table
    for (uint32_t a = start; a < end; a += 4)
    {
        const uint32_t i = *rd32(a);
        if (!ends_block(i)) preds[a + 4].push_back(a);
        if (auto t = (i & 1) ? std::nullopt : branch_target(a, i)) preds[*t].push_back(a);
        if (i != BCTR) continue;
        auto k = g_labels.find(a);
        const std::vector<uint32_t>* ls = k != g_labels.end() ? &k->second : a == cand ? labels : nullptr;
        if (ls) for (uint32_t l : *ls) preds[l].push_back(a);
        else open.push_back(a);
    }
    std::set<uint32_t> seen;
    std::vector<uint32_t> todo;
    std::optional<uint32_t> value;
    auto before = [&](uint32_t a) {                                                  // go on with what runs before `a`
        if (a == start) return false;                                                // nothing set it in this function
        auto p = preds.find(a);
        const std::vector<uint32_t>& from = p != preds.end() ? p->second : open;     // empty: dead code (padding nop)
        for (uint32_t x : from) if (seen.insert(x).second) todo.push_back(x);
        return true;
    };
    if (!before(use)) return std::nullopt;
    while (!todo.empty())
    {
        const uint32_t a = todo.back(), i = *rd32(a);
        todo.pop_back();
        if (changes_gpr(i, reg))
        {
            std::optional<uint32_t> v;
            if (OP(i) == 15 && RD(i) == reg && RA(i) == 0) v = (uint32_t)SIMM(i) << 16;
            else if (OP(i) == 14 && RD(i) == reg && RA(i) != 0)
            {
                v = flow_const(RA(i), a, cand, labels, depth + 1);
                if (v) *v += (uint32_t)SIMM(i);
            }
            if (!v || (value && *value != *v)) return std::nullopt;
            value = v;
            continue;
        }
        const bool call = (OP(i) == 18 || OP(i) == 16 || OP(i) == 19) && (i & 1);
        if (call && reg < 13) return std::nullopt;                                   // volatile: the callee may change it
        if (!before(a)) return std::nullopt;
    }
    return value;
}

// Loop with a strength-reduced table index (NSMBW 0x802C27DC):
//     li r21,0 ; li r30,0            (same block)
//   loop: cmplwi r21,17 ; bgt default ; ... lwzx r4,table,r30 ; mtctr r4 ; bctr
//     ... addi r21,r21,1 ; addi r30,r30,4 ; blt loop      (same block)
// The bound is checked on rI, the table is indexed by rS. Proves rS == 4*rI at every block boundary of the
// function, so at the bctr rS is 4 * (a value in the checked range). Requirements, over the whole function
// (prologue to the blr that no branch jumps past):
//   * rI and rS are callee-saved (r14-r31): calls in the loop do not touch them;
//   * every write of rS is `li rS,0` or `addi rS,rS,4`, every write of rI is `li rI,0` or `addi rI,rI,1`,
//     and each has exactly one partner of the matching kind in the same basic block (no branch or branch
//     target between them);
//   * no branch before the first `li` pair jumps past it (the pair runs before anything else in the function).
// `extra_targets` are the switch labels (branch targets that are not in b/bc instructions).
// `block_from` is the cmplwi: no branch may enter between it and the bctr.
bool induction_index(unsigned rS, unsigned rI, uint32_t bctr, uint32_t block_from, const std::vector<uint32_t>& extra_targets)
{
    if (rS < 14 || rI < 14 || rS == rI) return false;
    const auto prologue = find_prologue(bctr);
    const CodeRange* cr = code_at(bctr);
    if (!prologue || !cr) return false;
    const uint32_t start = *prologue, lim = cr->addr + cr->size;
    // end = first blr at or after the bctr that no branch of the function jumps past
    uint32_t end = 0, reach = bctr;
    for (uint32_t t : extra_targets) reach = std::max(reach, t);
    for (uint32_t a = start; a < lim && a - start < 0x10000; a += 4)
    {
        auto w = rd32(a);
        if (!w) return false;
        if (auto t = branch_target(a, *w); t && *t > a && *t < lim && *t - a < 0x10000) reach = std::max(reach, *t);
        if (*w == BLR && a >= reach) { end = a + 4; break; }
    }
    if (!end) return false;
    std::set<uint32_t> targets(extra_targets.begin(), extra_targets.end());
    for (uint32_t a = start; a < end; a += 4)
        if (auto t = branch_target(a, *rd32(a))) targets.insert(*t);
    auto is_branch = [](uint32_t i) { return OP(i) == 16 || OP(i) == 18 || OP(i) == 19; };
    for (uint32_t a = block_from + 4; a <= bctr; a += 4)                     // bound check .. bctr is one block
        if (targets.count(a)) return false;

    // kind of a write: 0 = li R,0 ; 1 = addi R,R,step ; -1 = anything else
    auto kind = [](uint32_t i, unsigned r, int step) {
        if (OP(i) != 14 || RD(i) != r) return -1;
        if (RA(i) == 0 && SIMM(i) == 0) return 0;
        if (RA(i) == r && SIMM(i) == step) return 1;
        return -1;
    };
    struct W { uint32_t a; int k; bool paired; };
    std::vector<W> ws, wi;
    for (uint32_t a = start; a < end; a += 4)
    {
        const uint32_t i = *rd32(a);
        const int g = writes_gpr(i);
        if (OP(i) == 46 && RD(i) <= std::max(rS, rI)) return false;          // lmw reloads a range of GPRs
        if (g == (int)rS) { int k = kind(i, rS, 4); if (k < 0) return false; ws.push_back({a, k, false}); }
        else if (g == (int)rI) { int k = kind(i, rI, 1); if (k < 0) return false; wi.push_back({a, k, false}); }
    }
    if (ws.empty() || ws.size() != wi.size()) return false;
    // block of an address: [lo, hi] without crossing a branch instruction or entering at a branch target
    auto block_of = [&](uint32_t a, uint32_t& lo, uint32_t& hi) {
        lo = a; while (lo > start && !targets.count(lo) && !is_branch(*rd32(lo - 4))) lo -= 4;
        hi = a; while (hi + 4 < end && !is_branch(*rd32(hi)) && !targets.count(hi + 4)) hi += 4;
    };
    uint32_t first_li = UINT32_MAX;
    for (W& s : ws)
    {
        uint32_t lo, hi;
        block_of(s.a, lo, hi);
        W* partner = nullptr;
        for (W& i : wi)
            if (!i.paired && i.k == s.k && i.a >= lo && i.a <= hi) { partner = &i; break; }
        if (!partner) return false;
        partner->paired = s.paired = true;
        if (s.k == 0) first_li = std::min(first_li, std::min(s.a, partner->a));
    }
    if (first_li == UINT32_MAX || first_li > bctr) return false;
    for (uint32_t a = start; a < first_li; a += 4)
        if (auto t = branch_target(a, *rd32(a)); t && *t > first_li && *t < end) return false;
    return true;
}
std::map<std::string, std::vector<uint32_t>> g_skips;
unsigned g_induction = 0;   // tables indexed by a 4x induction variable
unsigned g_flow = 0;        // table base found by flow_const only
void skip(const char* why, uint32_t bctr) { g_skips[why].push_back(bctr); }

std::optional<Switch> try_switch(uint32_t bctr)
{
    const CodeRange* cr = code_at(bctr);
    std::vector<std::pair<uint32_t, uint32_t>> back;   // (address, insn) going backwards
    for (uint32_t a = bctr - 4, n = 0; n < 40 && a >= cr->addr; a -= 4, n++)
    {
        auto w = rd32(a);
        if (!w || ends_block(*w)) break;
        back.push_back({a, *w});
    }
    auto find_writer = [&](size_t from, int reg) -> int {
        for (size_t k = from; k < back.size(); k++)
            if (writes_gpr(back[k].second) == reg) return (int)k;
        return -1;
    };
    int k_mtctr = -1;
    for (size_t k = 0; k < back.size(); k++)
        if ((back[k].second & 0xFC1FFFFF) == 0x7C0903A6) { k_mtctr = (int)k; break; }
    if (k_mtctr < 0) { skip("no mtctr", bctr); return std::nullopt; }
    const unsigned rX = RD(back[k_mtctr].second);
    int k_lwzx = find_writer(k_mtctr + 1, (int)rX);
    if (k_lwzx < 0 || OP(back[k_lwzx].second) != 31 || XO10(back[k_lwzx].second) != 23) { skip("ctr not from lwzx (vtable/function pointer)", bctr); return std::nullopt; }
    const uint32_t lw = back[k_lwzx].second;

    int rI = -1, rS = -1, k_slwi = -1, table_reg = -1, k_tab = -1;
    std::optional<uint32_t> table;
    bool by_flow = false;
    for (unsigned reg : {RA(lw), RB(lw)})
    {
        int k = find_writer(k_lwzx + 1, (int)reg);
        if (k < 0) continue;
        uint32_t d = back[k].second;
        if (OP(d) == 21 && ((d >> 11) & 31) == 2 && ((d >> 6) & 31) == 0 && ((d >> 1) & 31) == 29)
        {
            rS = (int)reg; rI = (int)RD(d);          // rlwinm rS, rI, 2, 0, 29  (slwi)
            k_slwi = k;
        }
        else if (OP(d) == 14 && RA(d) != 0)
        {
            int kl = find_writer(k + 1, (int)RA(d));
            if (kl >= 0 && OP(back[kl].second) == 15 && RA(back[kl].second) == 0)
            {
                table = (uint32_t)(SIMM(back[kl].second) << 16) + (uint32_t)SIMM(d);
                table_reg = (int)reg; k_tab = k;
            }
            else if (kl < 0)
            {
                auto v = far_const(RA(d), back[k].first);
                if (!v) { v = flow_const(RA(d), back[k].first, bctr, nullptr); by_flow = v.has_value(); }
                if (v) { table = *v + (uint32_t)SIMM(d); table_reg = (int)reg; k_tab = k; }
            }
        }
    }
    // No slwi: the other lwzx operand may be a loop induction variable kept at 4 * the bounded register
    // (checked over the whole function by induction_index once the bound register and the labels are known;
    // the backward window here may cross the loop label, so writes seen in it prove nothing either way).
    bool induction = false;
    if (rI < 0 && table && RA(lw) != RB(lw))
        for (unsigned reg : {RA(lw), RB(lw)})
            if ((int)reg != table_reg)
                for (size_t k = k_lwzx + 1; k < back.size(); k++)
                {
                    const uint32_t c = back[k].second;
                    if (OP(c) == 10 && !((c >> 21) & 1)) { rS = (int)reg; rI = (int)RA(c); induction = true; break; }
                }
    if (rI < 0 || !table) { skip("not a lis/addi + slwi table load", bctr); return std::nullopt; }
    // CodeWarrior often scales in place (slwi r0,r0,2). The bound check then sits before
    // the slwi, and at the bctr the register holds 4*index. The induction case behaves the same way.
    // The search starts at the slwi, not at the lis: a table base loaded before a loop leaves the lis in front of
    // the check (NSMBW DVDCancel 0x801CF458).
    const bool scaled = (rI == rS) || induction;
    const size_t bound_from = (size_t)(k_slwi + 1);

    // bound check: cmplwi crN, rI, K followed (closer to the bctr) by bgt/bge crN
    std::optional<unsigned> count;
    size_t k_cmp = 0;
    for (size_t k = bound_from; k < back.size() && !count; k++)
    {
        uint32_t c = back[k].second;
        if (writes_gpr(c) == rI) break;
        if (OP(c) != 10 || ((c >> 21) & 1) || RA(c) != (unsigned)rI) continue;
        const unsigned crf = (c >> 23) & 7, K = c & 0xFFFF;
        for (size_t j = k; j-- > 0;)
        {
            uint32_t b = back[j].second;
            const bool bclr = OP(b) == 19 && XO10(b) == 16 && !(b & 1);          // bgtlr: the default is a return
            if (OP(b) != 16 && !bclr) continue;
            const unsigned BO = (b >> 21) & 31, BI = (b >> 16) & 31;
            if ((BO & 0x1C) == 0x0C && BI == crf * 4 + 1) { count = K + 1; k_cmp = k; break; }   // bgt  -> 0..K
            if ((BO & 0x1C) == 0x04 && BI == crf * 4 + 0) { count = K; k_cmp = k; break; }       // bge  -> 0..K-1
        }
        if (!count) break;
    }
    if (!count) { skip("no cmplwi + bgt/bge bound", bctr); return std::nullopt; }
    // Index must survive to the bctr. In the induction case the window may cross the loop label (the loop setup
    // writes rI before it); the bound loop above already stops at a write of rI after the cmplwi, and the table
    // load must sit inside the cmplwi..bctr block with a base register written once in the whole function.
    if (!induction)
    {
        for (size_t k = 0; k < k_cmp; k++)                                       // between the bound check and the bctr
            if ((int)k != k_slwi && writes_gpr(back[k].second) == rI) { skip("index overwritten before bctr", bctr); return std::nullopt; }
    }
    else
    {
        const uint32_t d = k_tab >= 0 ? back[k_tab].second : 0;
        auto v = k_tab >= 0 && (size_t)k_tab < k_cmp ? far_const(RA(d), back[k_tab].first) : std::nullopt;
        if (!v || *v + (uint32_t)SIMM(d) != *table) { skip("table index not proven 4 * bounded register", bctr); return std::nullopt; }
    }
    // Induction case: the bound loop above already rejects a write of rI between the cmplwi and the bctr; rS
    // needs no check here, because induction_index proves rS == 4*rI at every block end and the bctr ends one.
    if (*count == 0 || *count > 4096) { skip("implausible case count", bctr); return std::nullopt; }

    Switch s{bctr, *table, (unsigned)(induction ? rS : rI), {}, 0, 0, 0};
    if (k_tab >= 0) { s.base_reg = RA(back[k_tab].second); s.base_at = back[k_tab].first; s.base_lo = SIMM(back[k_tab].second); }
    for (unsigned i = 0; i < *count; i++)
    {
        auto l = rd32(*table + 4 * i);
        if (!l || code_at(*l) != cr || (*l & 3)) { skip("label outside code", bctr); return std::nullopt; }
        if (scaled && i) { s.labels.push_back(s.labels[0]); s.labels.push_back(s.labels[0]); s.labels.push_back(s.labels[0]); }
        s.labels.push_back(*l);
    }
    if (induction)
    {
        std::vector<uint32_t> distinct(s.labels.begin(), s.labels.end());
        if (!induction_index((unsigned)rS, (unsigned)rI, bctr, back[k_cmp].first, distinct)) { skip("table index not proven 4 * bounded register", bctr); return std::nullopt; }
        g_induction++;
    }
    if (by_flow)
    {   // the base was found while the labels were unknown: it must still hold with them as edges
        auto v = flow_const(s.base_reg, s.base_at, bctr, &s.labels);
        if (!v || *v + (uint32_t)s.base_lo != *table) { skip("table base not proven by data flow", bctr); return std::nullopt; }
        g_flow++;
    }
    return s;
}

struct SavRes { uint32_t addr; const char* name; };

void find_savres(std::vector<SavRes>& out)
{
    struct Kind { unsigned op; int first; int step; const char* name; };
    static const Kind kinds[] = { {36, -0x48, 4, "_savegpr_"}, {32, -0x48, 4, "_restgpr_"},
                                  {54, -0x90, 8, "_savefpr_"}, {50, -0x90, 8, "_restfpr_"} };
    for (const CodeRange& c : g_code)
        for (uint32_t a = c.addr; a + 19 * 4 <= c.addr + c.size; a += 4)
            for (const Kind& k : kinds)
            {
                auto w0 = rd32(a);
                if (!w0 || OP(*w0) != k.op || RD(*w0) != 14 || SIMM(*w0) != k.first) continue;
                const unsigned base = RA(*w0);
                bool ok = true;
                for (int n = 1; n < 18 && ok; n++)
                {
                    auto w = rd32(a + 4 * n);
                    ok = w && OP(*w) == k.op && RD(*w) == unsigned(14 + n) && RA(*w) == base && SIMM(*w) == k.first + k.step * n;
                }
                auto end = rd32(a + 18 * 4);
                if (ok && end && *end == BLR) out.push_back({a, k.name});
            }
}

// Aligned-frame prologue `stwux r1,r1,rX` at a: the function starts at the frame setup before it
// (clrlwi r11,r1,27; mr r12,r1; subfic r11,r11,-N), i.e. up to 4 words back, stopping at padding or a block end.
uint32_t stwux_function_start(uint32_t a, uint32_t lo_lim)
{
    uint32_t start = a;
    for (int n = 0; n < 4 && start > lo_lim; n++)
    {
        auto p = rd32(start - 4);
        if (!p || *p == 0 || ends_block(*p) || OP(*p) == 16 || OP(*p) == 18) break;
        start -= 4;
    }
    return start;
}
bool is_stwux_r1(uint32_t w) { return OP(w) == 31 && XO10(w) == 183 && RD(w) == 1 && RA(w) == 1; }

std::optional<std::pair<uint32_t, uint32_t>> guess_function(const Switch& s)
{
    const CodeRange* cr = code_at(s.bctr);
    const uint32_t lo_lim = cr->addr, hi_lim = cr->addr + cr->size;
    std::optional<uint32_t> start;
    for (uint32_t a = s.bctr; a >= lo_lim && s.bctr - a < 0x4000; a -= 4)
    {
        auto w = rd32(a);
        if (w && OP(*w) == 37 && RD(*w) == 1 && RA(*w) == 1 && SIMM(*w) < 0)        // stwu r1, -N(r1)
        {
            start = a;
            auto p = rd32(a - 4);
            if (a > lo_lim && p && *p == MFLR_R0) start = a - 4;
            break;
        }
        if (w && is_stwux_r1(*w)) { start = stwux_function_start(a, lo_lim); break; }     // aligned frame
        if (a < s.bctr && w && *w == BLR) { start = flow_start(s.bctr); break; }     // leaf: no stack frame
        if (a == lo_lim) break;
    }
    if (!start) return std::nullopt;
    // alignment padding after the previous function's blr is not code (NSMBW 0x80100BC8: 2 zero words)
    while (*start < s.bctr) { auto w = rd32(*start); if (!w || *w != 0) break; *start += 4; }
    // next prologue bounds how far a function may reach
    uint32_t limit = hi_lim;
    for (uint32_t a = s.bctr + 4; a + 4 <= hi_lim; a += 4)
    {
        auto w = rd32(a);
        if (w && OP(*w) == 37 && RD(*w) == 1 && RA(*w) == 1 && SIMM(*w) < 0)
        { auto p = rd32(a - 4); limit = (p && *p == MFLR_R0) ? a - 4 : a; break; }
        if (w && is_stwux_r1(*w)) { limit = stwux_function_start(a, s.bctr + 4); break; }
    }
    auto blr_after = [&](uint32_t from) -> std::optional<uint32_t> {
        for (uint32_t a = from; a + 4 <= limit; a += 4) { auto w = rd32(a); if (w && *w == BLR) return a + 4; }
        return std::nullopt;
    };
    uint32_t hi = s.bctr;
    for (uint32_t l : s.labels) if (l < limit) hi = l > hi ? l : hi;
    auto end = blr_after(hi);
    if (!end) return std::nullopt;
    for (bool grew = true; grew;)          // case bodies often branch to a shared epilogue further down
    {
        grew = false;
        for (uint32_t a = *start; a < *end; a += 4)
        {
            auto w = rd32(a);
            if (!w || (*w & 1)) continue;                                            // skip bl
            uint32_t t = 0;
            if (OP(*w) == 18 && !(*w & 2)) t = a + (uint32_t)(((int32_t)(*w << 6)) >> 6 & ~3);
            else if (OP(*w) == 16 && !(*w & 2)) t = a + (uint32_t)(int32_t)(int16_t)(*w & 0xFFFC);
            else continue;
            if (t >= *end && t < limit) { if (auto e2 = blr_after(t)) { end = e2; grew = true; break; } }
        }
    }
    return std::make_pair(*start, *end - *start);
}

std::vector<uint8_t> load_file(const std::string& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) { fprintf(stderr, "cannot read %s\n", p.c_str()); exit(1); }
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void load_modules(const std::string& path)
{
    std::ifstream f(path);
    if (!f) { fprintf(stderr, "cannot read %s\n", path.c_str()); exit(1); }
    std::string dir = path.substr(0, path.find_last_of("/\\") + 1), line, image, kind;
    uint32_t load = 0, saddr = 0, ssize = 0;
    bool in_section = false;
    auto flush_section = [&] { if (in_section && kind == "code" && ssize) g_code.push_back({saddr, ssize}); in_section = false; kind.clear(); ssize = 0; };
    auto flush_module = [&] { flush_section(); if (!image.empty()) g_regions.push_back({load, load_file(dir + image)}); image.clear(); };
    while (std::getline(f, line))
    {
        if (line.rfind("[[module]]", 0) == 0) { flush_module(); continue; }
        if (line.rfind("[[module.section]]", 0) == 0) { flush_section(); in_section = true; continue; }
        auto eq = line.find(" = ");
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 3);
        if (!v.empty() && v.front() == '"') v = v.substr(1, v.size() - 2);
        if (!in_section && k == "image") image = v;
        else if (!in_section && k == "load_address") load = (uint32_t)strtoul(v.c_str(), nullptr, 0);
        else if (in_section && k == "address") saddr = (uint32_t)strtoul(v.c_str(), nullptr, 0);
        else if (in_section && k == "size") ssize = (uint32_t)strtoul(v.c_str(), nullptr, 0);
        else if (in_section && k == "kind") kind = v;
    }
    flush_module();
}
// Extent of a function nobody calls with bl (the DOL entry point, CodeWarrior's __start).
// Upstream XenonRecomp cuts it at its first unconditional b, so later branches land "outside" the
// function and are dropped (on NSMBW the jump to 0x800040F4 became a plain return).
// Scan forward, tracking the furthest forward branch target (within 4 KB); the function ends at the
// first b/blr/bctr/rfi at or past it.
std::optional<uint32_t> entry_extent(uint32_t entry)
{
    const CodeRange* cr = code_at(entry);
    if (!cr) return std::nullopt;
    const uint32_t lim = cr->addr + cr->size;
    uint32_t furthest = entry;
    for (uint32_t a = entry; a + 4 <= lim; a += 4)
    {
        auto w = rd32(a);
        if (!w) return std::nullopt;
        const uint32_t i = *w;
        if (ends_block(i) && a >= furthest) return a + 4 - entry;
        uint32_t tgt = 0;
        bool has = false;
        if (OP(i) == 16 && !(i & 1)) { int32_t bd = (int16_t)(i & 0xFFFC); tgt = (i & 2) ? (uint32_t)bd : a + bd; has = true; }
        if (OP(i) == 18 && !(i & 1)) { int32_t li = (int32_t)((i & 0x03FFFFFCu) << 6) >> 6; tgt = (i & 2) ? (uint32_t)li : a + li; has = true; }
        if (has && tgt > a && tgt < lim && tgt - entry < 0x1000 && tgt > furthest) furthest = tgt;
    }
    return std::nullopt;
}
} // namespace

int main(int argc, char** argv)
{
    std::string dol, modules, out_switch = "wii_switch_tables.toml", out_funcs = "wii_functions.toml";
    for (int i = 1; i < argc; i++)
    {
        std::string a = argv[i];
        if (a == "--modules" && i + 1 < argc) modules = argv[++i];
        else if (a == "--switch" && i + 1 < argc) out_switch = argv[++i];
        else if (a == "--functions" && i + 1 < argc) out_funcs = argv[++i];
        else dol = a;
    }
    if (dol.empty()) { fprintf(stderr, "usage: wii_analyse main.dol [--modules modules.toml] [--switch f.toml] [--functions f.toml]\n"); return 2; }
    std::vector<uint8_t> file = load_file(dol);
    WiiDol d;
    WiiDolError e = wii_dol_parse(file.data(), file.size(), &d);
    if (e) { fprintf(stderr, "%s: %s\n", dol.c_str(), wii_dol_error_string(e)); return 1; }
    for (int i = 0; i < d.section_count; i++)
    {
        const WiiDolSection& s = d.sections[i];
        g_regions.push_back({s.address, std::vector<uint8_t>(file.begin() + s.file_offset, file.begin() + s.file_offset + s.size)});
        if (s.is_text) g_code.push_back({s.address, s.size});
    }
    if (!modules.empty()) load_modules(modules);

    std::vector<Switch> switches;
    unsigned bctrs = 0;
    for (const CodeRange& c : g_code)
        for (uint32_t a = c.addr; a + 4 <= c.addr + c.size; a += 4)
            if (rd32(a) == BCTR) { bctrs++; if (auto s = try_switch(a)) { switches.push_back(*s); g_labels[a] = s->labels; } }
    // Second opinion, all tables known: the data flow must bring the same table base to every one, however it was found.
    unsigned proven = 0;
    for (const Switch& s : switches)
    {
        auto v = s.base_at ? flow_const(s.base_reg, s.base_at, s.bctr, &s.labels) : std::nullopt;
        if (v && *v + (uint32_t)s.base_lo == s.table) proven++;
        else if (v) { fprintf(stderr, "jump table at 0x%08X: base 0x%08X, but the data flow says 0x%08X\n", s.bctr, s.table, *v + (uint32_t)s.base_lo); return 1; }
        else { fprintf(stderr, "jump table at 0x%08X: base 0x%08X not confirmed by data flow\n", s.bctr, s.table); return 1; }
    }

    FILE* fs = fopen(out_switch.c_str(), "w");
    if (!fs) { perror(out_switch.c_str()); return 1; }
    fprintf(fs, "# generated by wii_analyse: %zu jump tables (of %u bctr)\n", switches.size(), bctrs);
    for (const Switch& s : switches)
    {
        fprintf(fs, "\n[[switch]]  # table at 0x%08X\nbase = 0x%08X\nr = %u\nlabels = [", s.table, s.bctr, s.reg);
        for (size_t i = 0; i < s.labels.size(); i++) fprintf(fs, "%s0x%08X", i ? ", " : "", s.labels[i]);
        fprintf(fs, "]\n");
    }
    fclose(fs);

    std::vector<SavRes> sr;
    find_savres(sr);
    FILE* ff = fopen(out_funcs.c_str(), "w");
    if (!ff) { perror(out_funcs.c_str()); return 1; }
    fprintf(ff, "# generated by wii_analyse: paste into [main] of the recompiler config\nfunctions = [\n");
    for (const SavRes& s : sr)
        for (int n = 14; n < 32; n++)
            fprintf(ff, "    { address = 0x%08X, size = 0x%X },  # %s%d\n", s.addr + 4 * (n - 14), (32 - n) * 4 + 4, s.name, n);
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> best;   // start -> (size, bctr)
    for (const Switch& s : switches)
        if (auto g = guess_function(s))
        {
            auto& b = best[g->first];
            if (g->second > b.first) b = {g->second, s.bctr};
        }
    // Functions do not overlap: a start found inside another function that has a jump table too is one of its blocks
    // (NSMBW 0x802238B0, behind an early blr inside 0x802237F0), unless something calls it.
    std::set<uint32_t> called;
    for (const CodeRange& c : g_code)
        for (uint32_t a = c.addr; a + 4 <= c.addr + c.size; a += 4)
            if (const uint32_t w = *rd32(a); OP(w) == 18 && (w & 1)) if (auto t = branch_target(a, w)) called.insert(*t);
    for (auto it = best.begin(); it != best.end();)
    {
        bool inside = false;
        for (auto& [start, sb] : best) inside |= start < it->first && it->first + it->second.first <= start + sb.first;
        if (inside && !called.count(it->first)) it = best.erase(it); else ++it;
    }
    unsigned guessed = 0;
    for (auto& [start, sb] : best)
    {
        fprintf(ff, "    { address = 0x%08X, size = 0x%X },  # has jump table at 0x%08X (heuristic, verify)\n", start, sb.first, sb.second);
        guessed++;
    }
    bool entry_listed = best.count(d.entry_point) != 0;
    for (const SavRes& s : sr) entry_listed |= d.entry_point >= s.addr && d.entry_point < s.addr + 18 * 4;
    if (!entry_listed)
    {
        if (auto sz = entry_extent(d.entry_point))
        {
            fprintf(ff, "    { address = 0x%08X, size = 0x%X },  # DOL entry point (__start)\n", d.entry_point, *sz);
            printf("entry point: 0x%08X size 0x%X\n", d.entry_point, *sz);
        }
        else fprintf(stderr, "  could not find the end of the entry function at 0x%08X\n", d.entry_point);
    }
    unsigned uncovered = 0;
    for (const Switch& s : switches)
    {
        bool ok = false;
        for (auto& [start, sb] : best)
            if (s.bctr >= start && s.bctr < start + sb.first)
            { ok = true; for (uint32_t l : s.labels) ok = ok && l >= start && l < start + sb.first; }
        if (!ok) { uncovered++; fprintf(stderr, "  no boundary covers switch at 0x%08X\n", s.bctr); }
    }
    fprintf(ff, "]\n");
    fclose(ff);

    printf("jump tables: %zu of %u bctr (%u indexed by a 4x induction variable)\n", switches.size(), bctrs, g_induction);
    printf("  table base confirmed by data flow: %u of %zu (%u found that way only)\n", proven, switches.size(), g_flow);
    for (auto& [why, at] : g_skips)
    {
        printf("  skipped %zu: %s", at.size(), why.c_str());
        if (at.size() <= 16) for (uint32_t a : at) printf(" %08X", a);               // a skipped table stops the game when it is reached
        printf("\n");
    }
    printf("save/restore helpers: %zu (%zu entry points)\n", sr.size(), sr.size() * 18);
    printf("function boundary suggestions: %u (switches not covered: %u)\n", guessed, uncovered);
    return 0;
}
