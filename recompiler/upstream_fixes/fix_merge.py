#!/usr/bin/env python3
"""WII-PATCH 4: merge split functions back together in Recompiler::Analyse.
usage: python3 fix_merge.py ~/XenonRecomp      (idempotent; needs fix_overlap.py first)
Upstream's Function::Analyze drops blocks after a gap, so a function ends early and the
scanner starts a fake one in its middle. The real one then branches (b/bc/bdnz) into the
fake one -> '// ERROR' tail calls and 'use of undeclared label'. Fix: if F branches into the
directly following G, and G is neither a bl target nor a config function, G becomes part of F."""
import re, sys, os
p = os.path.join(sys.argv[1] if len(sys.argv) > 1 else '.', 'XenonRecomp', 'recompiler.cpp')
s = open(p).read()
if 'WII-PATCH 4' in s: print('already patched'); sys.exit(0)
if 'WII-PATCH 2' not in s: print('run fix_overlap.py first'); sys.exit(1)
fix = r'''
{   // WII-PATCH 4: merge functions that were split in the middle
    std::unordered_set<size_t> blTargets, cfgStarts;
    for (auto& [address, size] : config.functions) cfgStarts.insert(address);
    auto codeAt = [&](size_t a) -> const uint32_t* {
        for (const auto& sec : image.sections)
            if ((sec.flags & SectionFlags_Code) && a >= sec.base && a + 4 <= sec.base + sec.size)
                return (const uint32_t*)(sec.data + (a - sec.base));
        return nullptr;
    };
    for (const auto& sec : image.sections)
    {
        if (!(sec.flags & SectionFlags_Code)) continue;
        for (size_t o = 0; o + 4 <= sec.size; o += 4)
        {
            uint32_t w = ByteSwap(*(const uint32_t*)(sec.data + o));
            if ((w >> 26) == 18 && (w & 1) && !(w & 2))
                blTargets.insert(sec.base + o + (size_t)(int64_t)(((int32_t)(w << 6)) >> 6 & ~3));
        }
    }
    auto branchesInto = [&](const Function& f, size_t lo, size_t hi) {
        for (size_t a = f.base; a < f.base + f.size; a += 4)
        {
            const uint32_t* p = codeAt(a);
            if (!p) continue;
            uint32_t w = ByteSwap(*p);
            if (w & 3) continue;                                   // skip bl / absolute
            size_t t;
            if ((w >> 26) == 18) t = a + (size_t)(int64_t)(((int32_t)(w << 6)) >> 6 & ~3);
            else if ((w >> 26) == 16) t = a + (size_t)(int64_t)(int16_t)(w & 0xFFFC);
            else continue;
            if (t >= lo && t < hi) return true;
        }
        return false;
    };
    size_t merged = 0;
    for (bool again = true; again;)
    {
        again = false;
        for (size_t i = 0; i + 1 < functions.size(); i++)
        {
            Function& f = functions[i]; Function& g = functions[i + 1];
            if (g.base != f.base + f.size || blTargets.count(g.base) || cfgStarts.count(g.base)) continue;
            if (!branchesInto(f, g.base, g.base + g.size) && !branchesInto(g, f.base, f.base + f.size)) continue;
            f.size += g.size;
            functions.erase(functions.begin() + i + 1);
            merged++; again = true; break;
        }
    }
    fmt::println("WII-PATCH: {} split functions merged", merged);
}
'''
pat = r'(\n([ \t]*)std::sort\(functions\.begin\(\), functions\.end\(\), \[\]\(auto& lhs, auto& rhs\) \{ return lhs\.base < rhs\.base; \}\);)'
m = re.search(pat, s)
if not m: print('ANCHOR NOT FOUND: std::sort(functions...)'); sys.exit(1)
ind = m.group(2)
s = s[:m.end()] + fix.replace('\n', '\n' + ind).rstrip() + s[m.end():]
if '#include <unordered_set>' not in s: s = s.replace('#include "recompiler.h"', '#include "recompiler.h"\n#include <unordered_set>', 1)
open(p, 'w').write(s); print('ok split functions get merged\npatched', p)
