#!/usr/bin/env python3
"""WII-PATCH 2: make functions from the config authoritative in Recompiler::Analyse.
usage: python3 fix_overlap.py ~/XenonRecomp      (idempotent, aborts if the anchor is missing)
Upstream follows `b` forward as if it were part of the same function. On Wii, CodeWarrior tail
calls make an auto-detected function swallow the next one up to its bctr, so the switch
labels after it land "outside function". Fix: auto functions are cut at the next config
function start; auto functions starting inside a config function are stretched to its end."""
import re, sys, os
p = os.path.join(sys.argv[1] if len(sys.argv) > 1 else '.', 'XenonRecomp', 'recompiler.cpp')
s = open(p).read()
if 'WII-PATCH 2' in s: print('already patched'); sys.exit(0)
fix = r'''{   // WII-PATCH 2: config functions are authoritative
        std::vector<std::pair<size_t, size_t>> cfg;
        for (auto& [address, size] : config.functions) cfg.emplace_back(address, size);
        std::sort(cfg.begin(), cfg.end());
        size_t cut = 0, grown = 0;
        for (auto& f : functions)
        {
            auto it = std::upper_bound(cfg.begin(), cfg.end(), std::make_pair(f.base, SIZE_MAX));
            if (it != cfg.begin())
            {
                auto pr = std::prev(it);
                if (pr->first == f.base) continue;                                   // a config function itself
                if (f.base < pr->first + pr->second && f.base + f.size < pr->first + pr->second)
                { f.size = pr->first + pr->second - f.base; grown++; continue; }      // starts inside one
            }
            if (it != cfg.end() && it->first < f.base + f.size) { f.size = it->first - f.base; cut++; }
        }
        fmt::println("WII-PATCH: {} auto functions cut at a config function, {} stretched", cut, grown);
    }
'''
pat = r'(\n([ \t]*)std::sort\(functions\.begin\(\), functions\.end\(\), \[\]\(auto& lhs, auto& rhs\) \{ return lhs\.base < rhs\.base; \}\);)'
s2, n = re.subn(pat, lambda m: '\n' + m.group(2) + fix.replace('\n', '\n' + m.group(2)).rstrip() + m.group(1), s, count=1)
if n != 1: print('ANCHOR NOT FOUND: std::sort(functions...)'); sys.exit(1)
if '#include <algorithm>' not in s2: s2 = s2.replace('#include "recompiler.h"', '#include "recompiler.h"\n#include <algorithm>', 1)
open(p, 'w').write(s2); print('ok config functions authoritative\npatched', p)
