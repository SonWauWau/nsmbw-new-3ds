#!/usr/bin/env python3
"""WII-PATCH 5: bdz/bdnz/bdnzf whose target lies outside the function.
usage: python3 fix_bdnz.py ~/XenonRecomp      (idempotent)
Upstream emits `goto loc_X` for these without a range check (b/bc already have one). Hand-written
library asm with many entry points (bl targets every few bytes) can loop back across an entry
point. Instead of uncompilable code we emit a loud trap plus a build-time warning, so the
address can be HLE'd or given a proper boundary later."""
import re, sys, os
p = os.path.join(sys.argv[1] if len(sys.argv) > 1 else '.', 'XenonRecomp', 'recompiler.cpp')
s = open(p).read()
if 'WII-PATCH 5' in s: print('already patched'); sys.exit(0)
GUARD = ('{{ const uint32_t t_ = insn.operands[{op}]; if (t_ < fn.base || t_ >= fn.base + fn.size) {{ '
         'fmt::println("WII-PATCH: loop branch at {{:X}} leaves function -> trap: {{:X}}", base, t_); '
         'println("\\t{cond} {{{{ ctx.lr = 0x{{:X}}; __builtin_trap(); }}}}", {args}base); }} else {line} }} // WII-PATCH 5')
edits = [
 ('bdz',   r'println\("\\tif \(\{\}\.u32 == 0\) goto loc_\{:X\};", ctr\(\), insn\.operands\[0\]\);', 0, 'if ({}.u32 == 0)', 'ctr(), '),
 ('bdnz',  r'println\("\\tif \(\{\}\.u32 != 0\) goto loc_\{:X\};", ctr\(\), insn\.operands\[0\]\);', 0, 'if ({}.u32 != 0)', 'ctr(), '),
 ('bdnzf', r'println\("\\tif \(\{\}\.u32 != 0 && !\{\}\.eq\) goto loc_\{:X\};", ctr\(\), cr\(insn\.operands\[0\] / 4\), insn\.operands\[1\]\);', 1,
           'if ({}.u32 != 0 && !{}.eq)', 'ctr(), cr(insn.operands[0] / 4), '),
]
for name, pat, op, cond, args in edits:
    m = re.search(pat, s)
    if not m: print('ANCHOR NOT FOUND:', name); sys.exit(1)
    rep = GUARD.format(op=op, cond=cond, args=args, line=m.group(0))
    s = s[:m.start()] + rep + s[m.end():]
    print('ok', name)
open(p, 'w').write(s); print('patched', p)
