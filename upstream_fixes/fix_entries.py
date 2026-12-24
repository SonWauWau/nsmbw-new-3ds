#!/usr/bin/env python3
"""WII-PATCH 4d: external entries are function starts; runs never cross sections.
usage: python3 fix_entries.py ~/XenonRecomp      (idempotent; needs fix_merge3.py first)

Found on NSMBW with the REL modules recompiled in (2026-12-07 night):
  sub_8006CFE0 ends with `b 0x8006D000`, the next function. In main.dol nothing else reaches 0x8006D000,
  so upstream's scanner kept it inside sub_8006CFE0. d_enemiesNP (module 3) calls it with `bl` and
  tail-calls it with `b` (0x81B63F10, 0x81B64094). Result: no sub_8006D000 (the bl cannot link) and
  every b became an unresolved-branch trap.
  Worse, fix_merge3 treated that module->DOL branch as a tie between function indices 8006CFE0 and
  81B63F10 and united everything in between into one run 8006CFE0-81B64098, which was rejected as too
  large: every DOL run inside it stayed split (35 -> 7 runs merged, 20 -> 361 trap sites; the ERROR
  returns that corrupted the heap pointer were back).

Fix 1 (Analyse, before WII-PATCH 4b): every `bl` target and every b/bc target reached from a DIFFERENT
section that lies strictly inside a function splits that function there, but only when the word before
the target ends a block (b, blr, bctr, rfi); otherwise the head would fall into the target, so it is
left alone and logged. The head keeps its symbol (size updated), the tail gets sub_<target>.
fix_merge2 then keeps the pair apart (bl target / entered from outside).
Fix 2 (WII-PATCH 4c run merge): a branch into another section never ties two functions; it is left to
the unresolved-branch trap if it still lands mid-function."""
import os, sys
p = os.path.join(sys.argv[1] if len(sys.argv) > 1 else '.', 'XenonRecomp', 'recompiler.cpp')
s = open(p).read()
if 'WII-PATCH 4d' in s: print('already patched'); sys.exit(0)
if 'WII-PATCH 4c' not in s: print('run fix_merge3.py first'); sys.exit(1)

ANCHOR1 = '''    {   // WII-PATCH 4b: merge functions that were split in the middle (v2)
'''
NEW1 = r'''    {   // WII-PATCH 4d: a bl target, or a b/bc target reached from another section, is a function start
        auto secOf = [&](size_t a) {
            auto it = image.sections.upper_bound(a);
            if (it == image.sections.begin()) return image.sections.end();
            --it;
            return a >= it->base && a < it->base + it->size ? it : image.sections.end();
        };
        std::set<size_t> entries;
        for (auto sec = image.sections.begin(); sec != image.sections.end(); ++sec)
        {
            if (!(sec->flags & SectionFlags_Code) || !sec->data) continue;
            for (size_t o = 0; o + 4 <= sec->size; o += 4)
            {
                const uint32_t w = ByteSwap(*(const uint32_t*)(sec->data + o));
                const size_t a = sec->base + o;
                size_t t;
                if (w & 2) continue;                                  // absolute
                if ((w >> 26) == 18) t = a + (size_t)(int64_t)(((int32_t)(w << 6)) >> 6 & ~3);
                else if ((w >> 26) == 16) t = a + (size_t)(int64_t)(int16_t)(w & 0xFFFC);
                else continue;
                const bool call = (w >> 26) == 18 && (w & 1);
                if (call || (!(w & 1) && secOf(t) != sec)) entries.insert(t);
            }
        }
        size_t split = 0, refused = 0;
        for (const size_t t : entries)
        {
            auto it = std::upper_bound(functions.begin(), functions.end(), t, [](size_t v, const Function& f) { return v < f.base; });
            if (it == functions.begin()) continue;
            --it;
            if (t <= it->base || t >= it->base + it->size) continue;  // already a start, or in no function
            const auto ps = secOf(t - 4);
            uint32_t prev = 0;
            if (ps != image.sections.end() && ps->data) prev = ByteSwap(*(const uint32_t*)(ps->data + (t - 4 - ps->base)));
            const bool ends = prev == 0x4E800020u || prev == 0x4E800420u || prev == 0x4C000064u || ((prev >> 26) == 18 && !(prev & 1));
            if (!ends)
            {
                fmt::println("WII-PATCH: entry {:X} inside sub_{:X} not split: the word before it ({:08X}) falls through", t, it->base, prev);
                refused++;
                continue;
            }
            const size_t headBase = it->base, tailSize = it->base + it->size - t;
            it->size = t - it->base;
            auto hs = image.symbols.find(headBase);
            if (hs != image.symbols.end() && hs->address == headBase) { Symbol sym = *hs; image.symbols.erase(hs); sym.size = t - headBase; image.symbols.insert(sym); }
            functions.insert(it + 1, Function(t, tailSize));
            image.symbols.emplace(fmt::format("sub_{:X}", t), t, tailSize, Symbol_Function);
            fmt::println("WII-PATCH: entry {:X} splits sub_{:X}", t, headBase);
            split++;
        }
        fmt::println("WII-PATCH: {} functions split at external entries, {} entries left inside (fall-through)", split, refused);
    }
''' + ANCHOR1
ANCHOR2 = '''                if (j == SIZE_MAX || functions[j].base == t) continue;    // proper tail call / outside code
'''
NEW2 = ANCHOR2 + '''                if (std::prev(image.sections.upper_bound(t)) != sec) continue; // WII-PATCH 4d: never tie across sections
'''
for name, a in (('start of WII-PATCH 4b', ANCHOR1), ('tie in WII-PATCH 4c', ANCHOR2)):
    if s.count(a) != 1:
        print(f'ANCHOR NOT FOUND (count {s.count(a)}): {name}'); sys.exit(1)
s = s.replace(ANCHOR1, NEW1).replace(ANCHOR2, NEW2)
if '#include <set>' not in s:
    s = '#include <set>\n' + s
open(p, 'w').write(s)
print('patched: WII-PATCH 4d (external entries split, no cross-section runs)')
