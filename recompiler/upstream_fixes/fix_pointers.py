#!/usr/bin/env python3
"""WII-PATCH 4i: a function that is only reached through a pointer stays a function.
usage: python3 fix_pointers.py ~/XenonRecomp      (idempotent; needs fix_merge3.py first)

Found on NSMBW (2026-12-23, audit after the stop in level 1-4): the merge steps 4b / 4c ask "is the start called or
branched to?", 4b does not look at pointers. Functions that only stand in a vtable / callback table and touch their
neighbour were merged into it and are missing from the function table. An indirect call to one stops the game
("indirect call to 0x..., which is not a recompiled function"):
  80095520, 81884640, 819520E0, 81BE8700 = `b <the function before>` (a virtual that forwards to its neighbour)
  8008D460, 8008D8B0 = behind a thunk `b +4` ; 8185ABD0 = a leaf between two others
  801FC480, 8189AAC0, 8020C7E8, 8020C7F4 = callbacks whose address is built with lis / addi

Fix (Analyse, after WII-PATCH 4c, i.e. on the final functions): every address inside a function that is a 32-bit word
in a data section or is built by lis + addi in the code becomes a function start, if
  * the word before it ends a block (b, blr, bctr, rfi) or is zero padding: nothing falls into it,
  * it is no label of a known jump table (those words are data too),
  * no branch and no jump table leads from one part into the middle of the other. A split there would cut a function
    (a data word can look like a code address by chance): it is left alone and logged."""
import os, sys
p = os.path.join(sys.argv[1] if len(sys.argv) > 1 else '.', 'XenonRecomp', 'recompiler.cpp')
s = open(p).read()
if 'WII-PATCH 4i' in s: print('already patched'); sys.exit(0)
if 'WII-PATCH 4c' not in s: print('run fix_merge3.py first'); sys.exit(1)

ANCHOR = '''        fmt::println("WII-PATCH: {} runs merged ({} functions absorbed), {} kept apart", accepted.size(), absorbed, rejected);
    }
'''
NEW = ANCHOR + r'''    {   // WII-PATCH 4i: pointer targets (vtables, callbacks) are function starts
        auto wordAt = [&](size_t a, uint32_t& w) -> bool {            // code words only
            auto it = image.sections.upper_bound(a);
            if (it == image.sections.begin()) return false;
            --it;
            if (!(it->flags & SectionFlags_Code) || !it->data || a < it->base || a + 4 > it->base + it->size) return false;
            w = ByteSwap(*(const uint32_t*)(it->data + (a - it->base)));
            return true;
        };
        std::set<size_t> pointers;
        for (const auto& sec : image.sections)
        {
            if (!sec.data) continue;
            uint32_t high[32]{}; bool known[32]{};                    // registers holding a lis value
            for (size_t o = 0; o + 4 <= sec.size; o += 4)
            {
                const uint32_t w = ByteSwap(*(const uint32_t*)(sec.data + o));
                if (!(sec.flags & SectionFlags_Code)) { pointers.insert(w); continue; }
                const uint32_t rd = (w >> 21) & 31, ra = (w >> 16) & 31;
                if (w == 0x4E800020u) { for (bool& k : known) k = false; }
                else if ((w >> 26) == 15) { known[rd] = ra == 0; high[rd] = w << 16; }
                else if ((w >> 26) == 14 && ra != 0 && known[ra])
                {
                    pointers.insert(uint32_t(high[ra] + (uint32_t)(int32_t)(int16_t)(w & 0xFFFF)));
                    if (rd == ra) known[rd] = false;
                }
            }
        }
        std::set<size_t> caseLabels;
        for (const auto& [at, table] : config.switchTables) for (const uint32_t l : table.labels) caseLabels.insert(l);
        size_t split = 0, refused = 0;
        for (const size_t t : pointers)
        {
            uint32_t w, prev;
            if ((t & 3) || caseLabels.count(t) || !wordAt(t, w) || w == 0 || !wordAt(t - 4, prev)) continue;
            auto it = std::upper_bound(functions.begin(), functions.end(), t, [](size_t v, const Function& f) { return v < f.base; });
            if (it == functions.begin()) continue;
            --it;
            const size_t base = it->base, end = it->base + it->size;
            if (t <= base || t >= end) continue;                      // already a start, or in no function
            const bool ends = prev == 0 || prev == 0x4E800020u || prev == 0x4E800420u || prev == 0x4C000064u || ((prev >> 26) == 18 && !(prev & 1));
            if (!ends) continue;                                      // a number that looks like an address
            size_t crossing = 0;
            auto cross = [&](size_t from, size_t to) {
                if (to < base || to >= end || (from < t) == (to < t) || to == t || to == base) return;
                crossing = from;
            };
            for (size_t a = base; a < end && !crossing; a += 4)
            {
                if (!wordAt(a, w)) continue;
                if ((w >> 26) == 18 && !(w & 2)) cross(a, a + (size_t)(int64_t)(((int32_t)(w << 6)) >> 6 & ~3));
                else if ((w >> 26) == 16 && !(w & 2)) cross(a, a + (size_t)(int64_t)(int16_t)(w & 0xFFFC));
                else if (auto k = config.switchTables.find((uint32_t)a); k != config.switchTables.end())
                    for (const uint32_t l : k->second.labels) cross(a, l);
            }
            if (crossing)
            {
                fmt::println("WII-PATCH: pointer target {:X} inside sub_{:X} not split: {:X} branches across it", t, base, crossing);
                refused++;
                continue;
            }
            it->size = t - base;
            auto hs = image.symbols.find(base);
            if (hs != image.symbols.end() && hs->address == base) { Symbol sym = *hs; image.symbols.erase(hs); sym.size = t - base; image.symbols.insert(sym); }
            functions.insert(it + 1, Function(t, end - t));
            image.symbols.emplace(fmt::format("sub_{:X}", t), t, end - t, Symbol_Function);
            fmt::println("WII-PATCH: pointer target {:X} splits sub_{:X}", t, base);
            split++;
        }
        fmt::println("WII-PATCH: {} functions split at pointer targets, {} left alone", split, refused);
    }
'''
if s.count(ANCHOR) != 1:
    print(f'ANCHOR NOT FOUND (count {s.count(ANCHOR)}): end of WII-PATCH 4c'); sys.exit(1)
s = s.replace(ANCHOR, NEW)
if '#include <set>' not in s:
    s = '#include <set>\n' + s
open(p, 'w').write(s)
print('patched: WII-PATCH 4i (pointer targets are function starts)')
