#!/usr/bin/env python3
"""WII-PATCH 4e: a `b` from another function to a stack-frame prologue is a tail call: split there.
usage: python3 fix_tailcall.py ~/XenonRecomp      (idempotent; needs fix_entries.py first)

Found on NSMBW 2026-12-12 (first run past WPADGetInfoAsync, trap in sub_800BCF54):
  0x8010CEF0 is a real function (stwu r1,-16(r1) prologue, ends in blr). Its entries are all plain `b`:
  800B3590 and 800B35B0 (366 KB away), 8010CEB0, and the fall-through `b` at the end of 8010CED0.
  No bl reaches it, all callers are in the same section, so upstream and WII-PATCH 4d kept it inside
  sub_8010CED0. fix_merge3 then saw 800B35xx -> 8010CEF0 as a branch into a function's middle, tied
  function indices 800B3540..8010CED0 and united everything in between into one run 800B3540-8010CFA0,
  which was rejected as too large: every split function inside it stayed split. One of them,
  800BCEE0 (cut at a dead `b` stub, like 801C7E00 before fix_merge3), trapped when the game reached it.

Fix (inside WII-PATCH 4d's split loop): an unconditional `b` (not bl, not absolute) whose target word is
`stwu r1,-N(r1)` (N > 0) adds the target as a candidate entry. It splits the containing function only if
at least one such `b` comes from OUTSIDE that function (a prologue reached only from inside its own
function, e.g. after an early-exit test, is left alone), and only when the word before the target ends a
block (the existing 4d rule, so the head never falls into the tail).
fix_merge2 then keeps the pair apart (the start is entered by a b from outside)."""
import os, sys
p = os.path.join(sys.argv[1] if len(sys.argv) > 1 else '.', 'XenonRecomp', 'recompiler.cpp')
s = open(p).read()
if 'WII-PATCH 4e' in s: print('already patched'); sys.exit(0)
if 'WII-PATCH 4d' not in s: print('run fix_entries.py first'); sys.exit(1)

A_DECL = '''        std::set<size_t> entries;
'''
N_DECL = A_DECL + '''        std::set<size_t> strongEntries;                              // WII-PATCH 4e: bl / cross-section
        std::multimap<size_t, size_t> tailSrc;                        // WII-PATCH 4e: prologue target -> b source
        auto isFramePrologue = [&](size_t t) -> bool {                // stwu r1,-N(r1)
            const auto ts = secOf(t);
            if (ts == image.sections.end() || !ts->data || !(ts->flags & SectionFlags_Code) || t + 4 > ts->base + ts->size) return false;
            const uint32_t x = ByteSwap(*(const uint32_t*)(ts->data + (t - ts->base)));
            return (x >> 16) == 0x9421 && (int16_t)(x & 0xFFFF) < 0;
        };
'''
A_ADD = '''                if (call || (!(w & 1) && secOf(t) != sec)) entries.insert(t);
'''
N_ADD = '''                if (call || (!(w & 1) && secOf(t) != sec)) { entries.insert(t); strongEntries.insert(t); }
                else if ((w >> 26) == 18 && !(w & 1) && isFramePrologue(t)) { entries.insert(t); tailSrc.emplace(t, a); } // WII-PATCH 4e
'''
A_SPLIT = '''            if (t <= it->base || t >= it->base + it->size) continue;  // already a start, or in no function
'''
N_SPLIT = A_SPLIT + '''            if (!strongEntries.count(t))                              // WII-PATCH 4e: tail-call entry needs a b from outside
            {
                bool outside = false;
                for (auto r = tailSrc.equal_range(t); r.first != r.second; ++r.first)
                    outside |= r.first->second < it->base || r.first->second >= it->base + it->size;
                if (!outside) continue;
            }
'''
for name, a in (('entries set in WII-PATCH 4d', A_DECL), ('entry collection in WII-PATCH 4d', A_ADD), ('split loop in WII-PATCH 4d', A_SPLIT)):
    if s.count(a) != 1:
        print(f'ANCHOR NOT FOUND (count {s.count(a)}): {name}'); sys.exit(1)
s = s.replace(A_DECL, N_DECL).replace(A_ADD, N_ADD).replace(A_SPLIT, N_SPLIT)
if '#include <map>' not in s:
    s = '#include <map>\n' + s
open(p, 'w').write(s)
print('patched: WII-PATCH 4e (b from another function to a stwu r1 prologue splits there)')
