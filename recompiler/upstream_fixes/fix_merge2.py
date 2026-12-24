#!/usr/bin/env python3
"""WII-PATCH 4b: fix_merge.py v2 (run it AFTER fix_merge.py; replaces its block).
usage: python3 fix_merge2.py ~/XenonRecomp      (idempotent)
Bug in v1: a function that was merged away kept its symbol, so ppc_func_mapping/shared header
still referenced it, and a `b` tail call from ANOTHER function into it had no implementation
(undefined reference sub_800661C0). v2:
 - a candidate is never merged if any b/bc from outside the pair targets its start
 - merged-away symbols are removed, the survivor's symbol gets the new size"""
import re, sys, os
p = os.path.join(sys.argv[1] if len(sys.argv) > 1 else '.', 'XenonRecomp', 'recompiler.cpp')
s = open(p).read()
if 'WII-PATCH 4b' in s: print('already patched'); sys.exit(0)
if 'WII-PATCH 4' not in s: print('run fix_merge.py first'); sys.exit(1)
NEW = r'''{   // WII-PATCH 4b: merge functions that were split in the middle (v2)
    std::unordered_set<size_t> blTargets, cfgStarts;
    std::unordered_multimap<size_t, size_t> branchSrc;           // b/bc target -> source address
    for (auto& [address, size] : config.functions) cfgStarts.insert(address);
    auto codeAt = [&](size_t a) -> const uint32_t* {
        for (const auto& sec : image.sections)
            if ((sec.flags & SectionFlags_Code) && a >= sec.base && a + 4 <= sec.base + sec.size)
                return (const uint32_t*)(sec.data + (a - sec.base));
        return nullptr;
    };
    auto branchTarget = [](uint32_t w, size_t a, size_t& t) -> bool {
        if (w & 2) return false;                                  // absolute
        if ((w >> 26) == 18) { t = a + (size_t)(int64_t)(((int32_t)(w << 6)) >> 6 & ~3); return true; }
        if ((w >> 26) == 16) { t = a + (size_t)(int64_t)(int16_t)(w & 0xFFFC); return true; }
        return false;
    };
    for (const auto& sec : image.sections)
    {
        if (!(sec.flags & SectionFlags_Code)) continue;
        for (size_t o = 0; o + 4 <= sec.size; o += 4)
        {
            uint32_t w = ByteSwap(*(const uint32_t*)(sec.data + o));
            size_t t, a = sec.base + o;
            if (!branchTarget(w, a, t)) continue;
            if (w & 1) { if ((w >> 26) == 18) blTargets.insert(t); }
            else branchSrc.emplace(t, a);
        }
    }
    auto branchesInto = [&](const Function& f, size_t lo, size_t hi) {
        for (size_t a = f.base; a < f.base + f.size; a += 4)
        {
            const uint32_t* p = codeAt(a);
            if (!p) continue;
            uint32_t w = ByteSwap(*p);
            size_t t;
            if ((w & 1) || !branchTarget(w, a, t)) continue;
            if (t >= lo && t < hi) return true;
        }
        return false;
    };
    auto enteredFromOutside = [&](size_t target, size_t lo, size_t hi) {
        auto r = branchSrc.equal_range(target);
        for (auto it = r.first; it != r.second; ++it) if (it->second < lo || it->second >= hi) return true;
        return false;
    };
    size_t merged = 0, keptTail = 0;
    for (bool again = true; again;)
    {
        again = false;
        for (size_t i = 0; i + 1 < functions.size(); i++)
        {
            Function& f = functions[i]; Function& g = functions[i + 1];
            if (g.base != f.base + f.size || blTargets.count(g.base) || cfgStarts.count(g.base)) continue;
            if (!branchesInto(f, g.base, g.base + g.size) && !branchesInto(g, f.base, f.base + f.size)) continue;
            if (enteredFromOutside(g.base, f.base, g.base + g.size)) { keptTail++; continue; }
            const size_t gBase = g.base;
            f.size += g.size;
            functions.erase(functions.begin() + i + 1);
            auto gs = image.symbols.find(gBase);
            if (gs != image.symbols.end() && gs->address == gBase) image.symbols.erase(gs);
            auto fs = image.symbols.find(f.base);
            if (fs != image.symbols.end() && fs->address == f.base)
            {
                Symbol sym = *fs; image.symbols.erase(fs);
                sym.size = f.size; image.symbols.insert(sym);
            }
            merged++; again = true; break;
        }
    }
    fmt::println("WII-PATCH: {} split functions merged, {} kept apart (tail-call targets)", merged, keptTail);
}'''
pat = r'\{   // WII-PATCH 4: merge functions that were split in the middle.*?split functions merged", merged\);\s*\n\s*\}'
s2, n = re.subn(pat, lambda m: NEW.replace('\n', '\n    '), s, count=1, flags=re.S)
if n != 1: print('ANCHOR NOT FOUND: WII-PATCH 4 block'); sys.exit(1)
if '#include <unordered_map>' not in s2: s2 = s2.replace('#include "recompiler.h"', '#include "recompiler.h"\n#include <unordered_map>', 1)
open(p, 'w').write(s2); print('ok merge v2: tail-call targets kept, symbols cleaned\npatched', p)
