#!/usr/bin/env python3
"""WII-PATCH 3: Function::Analyze must not end a block on Broadway paired-single opcodes.
usage: python3 fix_ps_analyze.py ~/XenonRecomp      (idempotent)
Xenon's disassembler doesn't know opcode 4 (ps_*) and 56-61 (psq_*), returns no opcode, and
upstream treats that as "end of function". Functions got split in the middle, so loops
(bdnz) jumped to labels before the function start -> 'use of undeclared label'."""
import re, sys, os
p = os.path.join(sys.argv[1] if len(sys.argv) > 1 else '.', 'XenonAnalyse', 'function.cpp')
s = open(p).read()
if 'WII-PATCH 3' in s: print('already patched'); sys.exit(0)
pat = r'else if \(insn\.opcode == nullptr\)'
rep = ('else if (insn.opcode == nullptr && op != 4 && !(op >= 56 && op <= 61)) '
       '// WII-PATCH 3: Broadway paired singles are real code')
s2, n = re.subn(pat, rep, s, count=1)
if n != 1: print('ANCHOR NOT FOUND: insn.opcode == nullptr'); sys.exit(1)
open(p, 'w').write(s2); print('ok paired singles keep the function going\npatched', p)
