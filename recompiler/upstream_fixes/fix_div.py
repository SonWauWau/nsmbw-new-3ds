#!/usr/bin/env python3
"""WII-PATCH 4g: divw / divwu never trap (PowerPC gives a result, x86 raises SIGFPE).
usage: python3 fix_div.py ~/XenonRecomp      (idempotent; needs apply_wii_patch.py first)

Found on NSMBW 2026-12-12 night (first run into the world map after the opening cutscene, ~retrace 5435):
host signal 8 in module function sub_819A70A0, which does `li r9,0` and then three `divw x,x,r9` (the compiler
folded a zero divisor in; the results are stored as halfwords). Upstream emits `rD.s32 = rA.s32 / rB.s32`:
undefined behaviour in C, and the x86 idiv traps. On the Wii the instruction completes.

Result for the undefined cases, FROM MEMORY of Dolphin's interpreter (divwx / divwux), not checked against its
source or hardware:
  divw  rA / 0 and 0x80000000 / -1  ->  0xFFFFFFFF if rA is negative, else 0
  divwu rA / 0                      ->  0
XER[OV] (the o forms) is not modelled anywhere in this recompiler; the record forms keep upstream's cr0 line.
Operands are copied first: rD may be rA or rB. DIVD/DIVDU (64-bit) are left alone: Broadway has none and
test_gpr32_audit.py fails on any 64-bit division in the generated code."""
import os, sys
p = os.path.join(sys.argv[1] if len(sys.argv) > 1 else '.', 'XenonRecomp', 'recompiler.cpp')
s = open(p).read()
if 'WII-PATCH 4g' in s: print('already patched'); sys.exit(0)
if 'WII-PATCH' not in s: print('run apply_wii_patch.py first'); sys.exit(1)

A_DIVW = '''    case PPC_INST_DIVW:
        println("\\t{}.s32 = {}.s32 / {}.s32;", r(insn.operands[0]), r(insn.operands[1]), r(insn.operands[2]));
'''
N_DIVW = '''    case PPC_INST_DIVW:  // WII-PATCH 4g: no trap on / 0 or INT_MIN / -1 (result as Dolphin, from memory)
        println("\\t{{ const int32_t a_ = {}.s32, b_ = {}.s32; {}.s32 = (b_ == 0 || (a_ == (int32_t)0x80000000 && b_ == -1)) ? (a_ < 0 ? -1 : 0) : a_ / b_; }}",
            r(insn.operands[1]), r(insn.operands[2]), r(insn.operands[0]));
'''
A_DIVWU = '''    case PPC_INST_DIVWU:
        println("\\t{}.u32 = {}.u32 / {}.u32;", r(insn.operands[0]), r(insn.operands[1]), r(insn.operands[2]));
'''
N_DIVWU = '''    case PPC_INST_DIVWU:  // WII-PATCH 4g: no trap on / 0 (result 0, as Dolphin, from memory)
        println("\\t{{ const uint32_t a_ = {}.u32, b_ = {}.u32; {}.u32 = b_ == 0 ? 0 : a_ / b_; }}",
            r(insn.operands[1]), r(insn.operands[2]), r(insn.operands[0]));
'''
for name, a in (('divw emitter', A_DIVW), ('divwu emitter', A_DIVWU)):
    if s.count(a) != 1:
        print(f'ANCHOR NOT FOUND (count {s.count(a)}): {name}'); sys.exit(1)
s = s.replace(A_DIVW, N_DIVW).replace(A_DIVWU, N_DIVWU)
open(p, 'w').write(s)
print('patched: WII-PATCH 4g (divw / divwu by zero and INT_MIN / -1 do not trap)')
