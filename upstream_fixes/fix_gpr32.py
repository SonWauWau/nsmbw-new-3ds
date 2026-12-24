#!/usr/bin/env python3
"""WII-PATCH 4f: 32-bit guest registers (Broadway is a 32-bit CPU; XenonRecomp models the 64-bit Xenon).
usage: python3 fix_gpr32.py ~/XenonRecomp      (idempotent; needs apply_wii_patch.py first)

Why (2026-12-12, HANDOFF item 13): on the 32-bit ARM11 every 64-bit register add/move/store is two
instructions. measure_arm_size.py: 136.2 -> 121.9 MB alone, 46.6 -> 37.8 MB with out-of-line loads/stores.

1. ppc_context.h, union PPCRegister (GPRs, ctr, reserved): s64 and u64 become 32-bit UNSIGNED storage
   (aliasing u32), the double f64 member goes (it made the union 8 bytes). lr becomes uint32_t.
   Unsigned on purpose: the emitted code only writes .s64 or reads it in add/sub/mul/neg/copy, whose low
   32 bits are the same in modular arithmetic, and unsigned wraps without -fwrapv (signed int32 overflow
   would be undefined behaviour). test_gpr32_audit.py checks the generated code for any signed or 64-bit
   use (.s64 compared/shifted/divided/converted, rotateleft64, << 32 ...), which also catches PPC64-only
   instructions (srad, sld, rldicl...) if one were ever emitted.
2. recompiler.cpp, rlwinm: upstream emits rotl64(x | x << 32, n) & mask64 (the PPC64 definition). Its low
   32 bits are always rotl32(x, n) & (uint32_t)mask64, so emit that (with 32-bit storage the << 32 would be
   undefined behaviour; it is also one ARM instruction)."""
import os, sys
root = sys.argv[1] if len(sys.argv) > 1 else '.'
ph = os.path.join(root, 'XenonUtils', 'ppc_context.h')
pr = os.path.join(root, 'XenonRecomp', 'recompiler.cpp')
h = open(ph).read(); r = open(pr).read()
if 'WII-PATCH 4f' in h and 'WII-PATCH 4f' in r: print('already patched'); sys.exit(0)
if 'WII-PATCH 4f' in h or 'WII-PATCH 4f' in r: print('half patched (only one of ppc_context.h / recompiler.cpp): restore both'); sys.exit(1)
if 'WII-PATCH' not in h: print('run apply_wii_patch.py first'); sys.exit(1)

A_REG = '''    int32_t s32;
    uint32_t u32;
    int64_t s64;
    uint64_t u64;
    float f32;
    double f64;
};'''
N_REG = '''    int32_t s32;
    uint32_t u32;
    uint32_t s64;   // WII-PATCH 4f: 32-bit storage, unsigned (wraps); see upstream_fixes/fix_gpr32.py
    uint32_t u64;   // WII-PATCH 4f
    float f32;
};'''
A_LR = '''    uint64_t lr;
'''
N_LR = '''    uint32_t lr;    // WII-PATCH 4f
'''
A_RLW = '''        println("\\t{}.u64 = __builtin_rotateleft64({}.u32 | ({}.u64 << 32), {}) & 0x{:X};", r(insn.operands[0]), r(insn.operands[1]), r(insn.operands[1]), insn.operands[2], ComputeMask(insn.operands[3] + 32, insn.operands[4] + 32));
'''
N_RLW = '''        // WII-PATCH 4f: low 32 bits of the PPC64 form rotl64(x | x << 32, n) & mask64
        println("\\t{}.u64 = __builtin_rotateleft32({}.u32, {}) & 0x{:X};", r(insn.operands[0]), r(insn.operands[1]), insn.operands[2], (uint32_t)ComputeMask(insn.operands[3] + 32, insn.operands[4] + 32));
'''
for name, text, a in (('PPCRegister 64-bit members', h, A_REG), ('PPCContext lr', h, A_LR), ('rlwinm emitter', r, A_RLW)):
    if text.count(a) != 1:
        print(f'ANCHOR NOT FOUND (count {text.count(a)}): {name}'); sys.exit(1)
h = h.replace(A_REG, N_REG).replace(A_LR, N_LR)
r = r.replace(A_RLW, N_RLW)
open(ph, 'w').write(h); open(pr, 'w').write(r)
print('patched: WII-PATCH 4f (32-bit GPR storage, 32-bit lr, rlwinm as rotl32)')
