#!/usr/bin/env python3
"""What each guest function costs with everything it calls, from --prof-stack FILE of the host launcher (2026-12-23).
  prof_stack.py BINARY FILE RETRACES INSTR [--under SYMBOL] [--top N] [--children SYMBOL]
INSTR: --prof-rip-instr's N. Prints thousands of x86 instructions per retrace: with callees, own. --under: only chains through SYMBOL.
--children: what SYMBOL calls directly, by cost."""
import bisect, collections, sys
sys.path.insert(0, __file__.rsplit('/', 1)[0])
from prof_rip import load_syms
a = sys.argv[1:]; opt = {}
for k in ('--under', '--top', '--children'):
    if k in a: i = a.index(k); opt[k] = a[i + 1]; del a[i:i + 2]
syms = load_syms(a[0]); adr = [x[0] for x in syms]; per = float(a[3]) / float(a[2]) / 1e3
base = next(x[0] for x in syms if x[1].startswith('wii_launcher_main'))
incl, own, kids, total = collections.Counter(), collections.Counter(), collections.Counter(), 0
name = {}
def sym(p):
    if p not in name:
        i = bisect.bisect_right(adr, p) - 1; n = syms[i][1].split('(')[0] if i >= 0 else '?'
        name[p] = n.replace('__imp__', '')
    return name[p]
f = open(a[1]); off = int(f.readline().split()[1], 16) - base
for l in f:
    c = [sym(int(x, 16) - off - (1 if i else 0)) for i, x in enumerate(l.split())]
    if '--under' in opt and opt['--under'] not in c: continue
    total += 1
    if c: own[c[0]] += 1
    for n in set(c): incl[n] += 1
    if '--children' in opt and opt['--children'] in c:
        i = c.index(opt['--children']); kids[c[i - 1] if i else '(itself)'] += 1
print(f'{total} samples, {total * per:.0f} K instructions per retrace')
for n, k in (kids if '--children' in opt else incl).most_common(int(opt.get('--top', 60))): print(f'{k * per:9.1f} {own[n] * per:9.1f}  {n}')
