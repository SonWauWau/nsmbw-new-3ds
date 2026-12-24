#!/usr/bin/env python3
"""WII-PATCH: harden XenonAnalyse/function.cpp Function::Analyze for Wii DOLs.
usage: python3 fix_function_analyze.py ~/XenonRecomp     (idempotent, aborts if an anchor is missing)
 1. conditional blr/bctr looked up its fall-through block by offset instead of address
    -> a fresh duplicate block on every visit (endless block growth = std::bad_alloc)
 2. bc to an address before the function start (CodeWarrior loops/tail branches) produced a
    size_t-underflowed block -> treat it like upstream already treats `b` before base
 3. safety cap: >65536 blocks means analysis is runaway; stop and report the address"""
import re, sys, os
p = os.path.join(sys.argv[1] if len(sys.argv) > 1 else '.', 'XenonAnalyse', 'function.cpp')
s = open(p).read()
if 'WII-PATCH' in s: print('already patched'); sys.exit(0)
edits = [
 ('fall-through lookup by address',
  r'size_t lBlock = fn\.SearchBlock\(lBase\);',
  'size_t lBlock = fn.SearchBlock(base + lBase); // WII-PATCH'),
 ('bc before function start',
  r'(\n([ \t]*)size_t rBlock = fn\.SearchBlock\(base \+ rBase\);)',
  r'\n\2if (branchDest < base) { RESTORE_DATA(); continue; } // WII-PATCH\1'),
 ('runaway cap',
  r'(\n([ \t]*)auto& curBlock = blocks\[blockStack\.back\(\)\];)',
  r'\n\2if (blocks.size() > 65536) { fprintf(stderr, "WII-PATCH: runaway analysis at 0x%zX, truncated\\n", base); break; }\1'),
]
for name, pat, rep in edits:
    s2, n = re.subn(pat, rep, s, count=1)
    if n != 1: print('ANCHOR NOT FOUND:', name); sys.exit(1)
    s = s2; print('ok', name)
if '#include <cstdio>' not in s: s = '#include <cstdio>\n' + s
open(p, 'w').write(s); print('patched', p)
