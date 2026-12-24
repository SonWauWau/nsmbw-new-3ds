#!/usr/bin/env python3
"""WII-PATCH 4c: merge RUNS of split functions, and trap on unresolved branches.
usage: python3 fix_merge3.py ~/XenonRecomp      (idempotent; needs fix_merge2.py first)

Found on NSMBW (2026-12-07): GXSetIndTexMtx-like sub_801C7E00 is
    7E00: addi/stwu/cmplwi/ble 0x7E3C (x3) ; b 0x7E38
    7E2C, 7E30, 7E34: b 0x7E3C              (dead stubs, nothing reaches them)
    7E38: li r6,0 ; 7E3C: shared body ... addi r1,r1,64 ; blr
Upstream Function::Analyze drops every block after the unreached gap 7E2C-7E37, so the scanner makes
5 functions. fix_merge2 only merges ADJACENT pairs, and none of them qualifies. Each `ble 0x7E3C` is a
branch into the MIDDLE of sub_801C7E38, which upstream emits as `// ERROR 801C7E3C` + `return;`: the
function returns without popping its 64-byte frame. Every caller then runs with r1 0x40 too low, and
_restgpr_N reads the saved registers from the wrong slots (NSMBW: a heap pointer became 3 -> exit 3 in
the EGG heap alloc sub_802B9430). On main.dol there were 352 such ERROR sites in 154 functions.

Fix 1 (Analyse, after WII-PATCH 4b): every non-link relative b/bc whose target lies inside ANOTHER
function but not at its start ties the source and target functions together; overlapping ties form a
run. A run is merged into its first function only if no other function start inside it is a bl/bcl
target, a config function, a 32-bit word in a data section (vtable / callback pointer), or the target
of a b/bc from outside the run. A run blocked only by a b/bc from the function directly before or after
it grows by that function and is checked again. Runs larger than 0x8000 bytes are never merged.
Fix 2 (Recompile): a branch or call to an address that is not a function start (`// ERROR X`) now
emits `{ ctx.lr = 0xSITE; __builtin_trap(); }` (same convention as WII-PATCH 5/6) and logs
"WII-PATCH: unresolved branch at SITE -> X, trap" instead of returning silently."""
import os, sys
p = os.path.join(sys.argv[1] if len(sys.argv) > 1 else '.', 'XenonRecomp', 'recompiler.cpp')
s = open(p).read()
if 'WII-PATCH 4c' in s: print('already patched'); sys.exit(0)
if 'WII-PATCH 4b' not in s: print('run fix_merge2.py first'); sys.exit(1)

ANCHOR1 = '''        fmt::println("WII-PATCH: {} split functions merged, {} kept apart (tail-call targets)", merged, keptTail);
    }
'''
NEW1 = ANCHOR1 + r'''    {   // WII-PATCH 4c: merge runs of split functions crossed by a branch into a function's middle
        std::unordered_set<size_t> callTargets, cfgStarts, dataWords;
        std::unordered_multimap<size_t, size_t> branchSrc;           // b/bc target -> source address
        for (auto& [address, size] : config.functions) cfgStarts.insert(address);
        auto branchTarget = [](uint32_t w, size_t a, size_t& t) -> bool {
            if (w & 2) return false;                                  // absolute
            if ((w >> 26) == 18) { t = a + (size_t)(int64_t)(((int32_t)(w << 6)) >> 6 & ~3); return true; }
            if ((w >> 26) == 16) { t = a + (size_t)(int64_t)(int16_t)(w & 0xFFFC); return true; }
            return false;
        };
        for (const auto& sec : image.sections)
        {
            if (!sec.data) continue;
            for (size_t o = 0; o + 4 <= sec.size; o += 4)
            {
                const uint32_t w = ByteSwap(*(const uint32_t*)(sec.data + o));
                if (!(sec.flags & SectionFlags_Code)) { dataWords.insert(w); continue; }
                size_t t, a = sec.base + o;
                if (!branchTarget(w, a, t)) continue;
                if (w & 1) callTargets.insert(t); else branchSrc.emplace(t, a);
            }
        }
        auto indexOf = [&](size_t a) -> size_t {                     // function containing a, or SIZE_MAX
            auto it = std::upper_bound(functions.begin(), functions.end(), a, [](size_t v, const Function& f) { return v < f.base; });
            if (it == functions.begin()) return SIZE_MAX;
            --it;
            return a < it->base + it->size ? (size_t)(it - functions.begin()) : SIZE_MAX;
        };
        std::vector<std::pair<size_t, size_t>> ties;                  // [lo, hi] function indices
        for (size_t i = 0; i < functions.size(); i++)
        {
            const Function& f = functions[i];
            for (size_t a = f.base; a < f.base + f.size; a += 4)
            {
                auto sec = std::prev(image.sections.upper_bound(a));
                if (!(sec->flags & SectionFlags_Code) || !sec->data || a + 4 > sec->base + sec->size) continue;
                const uint32_t w = ByteSwap(*(const uint32_t*)(sec->data + (a - sec->base)));
                size_t t;
                if ((w & 1) || !branchTarget(w, a, t)) continue;
                if (t >= f.base && t < f.base + f.size) continue;
                const size_t j = indexOf(t);
                if (j == SIZE_MAX || functions[j].base == t) continue;    // proper tail call / outside code
                ties.emplace_back(std::min(i, j), std::max(i, j));
            }
        }
        std::vector<std::pair<size_t, size_t>> runs;
        auto unite = [&](std::vector<std::pair<size_t, size_t>> in) {     // overlapping index ranges -> one run
            std::sort(in.begin(), in.end());
            runs.clear();
            for (auto& x : in)
                if (!runs.empty() && x.first <= runs.back().second) runs.back().second = std::max(runs.back().second, x.second);
                else runs.push_back(x);
        };
        unite(ties);
        // 0 = ok, 1 = rejected (reason in why), 2 = grow to the neighbour in lo/hi
        auto check = [&](size_t& lo, size_t& hi, std::string& why) -> int {
            const size_t L = functions[lo].base, H = functions[hi].base + functions[hi].size;
            if (H - L > 0x8000) { why = "run larger than 0x8000 bytes"; return 1; }
            for (size_t k = lo + 1; k <= hi; k++)
            {
                const size_t b = functions[k].base;
                if (callTargets.count(b)) { why = fmt::format("{:X} is a call target", b); return 1; }
                if (cfgStarts.count(b)) { why = fmt::format("{:X} is a config function", b); return 1; }
                if (dataWords.count(b)) { why = fmt::format("{:X} is referenced from data", b); return 1; }
                auto r = branchSrc.equal_range(b);
                for (auto it = r.first; it != r.second; ++it)
                {
                    if (it->second >= L && it->second < H) continue;
                    const size_t m = indexOf(it->second);
                    if (m != SIZE_MAX && lo > 0 && m == lo - 1) { lo = m; return 2; }
                    if (m != SIZE_MAX && m == hi + 1) { hi = m; return 2; }
                    why = fmt::format("{:X} is entered by a branch at {:X} from outside", b, it->second);
                    return 1;
                }
            }
            return 0;
        };
        for (bool again = true; again;)                               // grow runs to a fixpoint, re-uniting each time
        {
            again = false;
            for (auto& run : runs)
            {
                size_t lo = run.first, hi = run.second;
                std::string why;
                if (check(lo, hi, why) == 2) { run = { lo, hi }; again = true; break; }
            }
            if (again) unite(runs);
        }
        std::vector<std::pair<size_t, size_t>> accepted;
        size_t rejected = 0;
        for (auto& run : runs)
        {
            size_t lo = run.first, hi = run.second;
            std::string why;
            if (check(lo, hi, why) == 0) { accepted.push_back(run); continue; }
            fmt::println("WII-PATCH: run {:X}-{:X} kept apart: {}", functions[lo].base, functions[hi].base + functions[hi].size, why);
            rejected++;
        }
        size_t absorbed = 0;
        for (auto it = accepted.rbegin(); it != accepted.rend(); ++it)
        {
            const size_t lo = it->first, hi = it->second;
            Function& f = functions[lo];
            const size_t newSize = functions[hi].base + functions[hi].size - f.base;
            fmt::println("WII-PATCH: run {:X}-{:X} merged ({} functions)", f.base, f.base + newSize, hi - lo + 1);
            for (size_t k = lo + 1; k <= hi; k++)
            {
                auto gs = image.symbols.find(functions[k].base);
                if (gs != image.symbols.end() && gs->address == functions[k].base) image.symbols.erase(gs);
            }
            f.size = newSize;
            auto fs = image.symbols.find(f.base);
            if (fs != image.symbols.end() && fs->address == f.base)
            {
                Symbol sym = *fs; image.symbols.erase(fs);
                sym.size = f.size; image.symbols.insert(sym);
            }
            absorbed += hi - lo;
            functions.erase(functions.begin() + lo + 1, functions.begin() + hi + 1);
        }
        fmt::println("WII-PATCH: {} runs merged ({} functions absorbed), {} kept apart", accepted.size(), absorbed, rejected);
    }
'''
ANCHOR2 = '''                else
                {
                    println("\\t// ERROR {:X}", address);
                }'''
NEW2 = '''                else
                {
                    println("\\t// ERROR {:X}", address);
                    println("\\t{{ ctx.lr = 0x{:X}; __builtin_trap(); }}", base); // WII-PATCH 4c: never return silently
                    fmt::println("WII-PATCH: unresolved branch at {:X} -> {:X}, trap", base, address);
                }'''
for name, a in (('end of WII-PATCH 4b', ANCHOR1), ('ERROR in printFunctionCall', ANCHOR2)):
    if s.count(a) != 1: print(f'ANCHOR NOT FOUND (count {s.count(a)}): {name}'); sys.exit(1)
s = s.replace(ANCHOR1, NEW1, 1).replace(ANCHOR2, NEW2, 1)
if '#include <unordered_map>' not in s: s = s.replace('#include "recompiler.h"', '#include "recompiler.h"\n#include <unordered_map>', 1)
open(p, 'w').write(s); print('ok merge v3: runs merged, unresolved branches trap\npatched', p)
