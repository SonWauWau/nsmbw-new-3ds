#!/usr/bin/env python3
"""Hottest instruction groups of one function in a --prof-rip file: tools/prof_hot.py BINARY RIPFILE FUNCTION [GROUPS 6]"""
import subprocess, collections, re, sys
E, R, F = sys.argv[1:4]; top = int(sys.argv[4]) if len(sys.argv) > 4 else 6; W = 14
sy = [l.split() for l in subprocess.run(['nm', '-S', E], capture_output=True, text=True).stdout.splitlines()]
anchor = next(int(x[0], 16) for x in sy if x[-1].startswith(('_Z17wii_launcher_main', 'wii_launcher_main')))
lo, sz = next((int(x[0], 16), int(x[1], 16)) for x in sy if len(x) == 4 and x[3] == F)
f = open(R); off = int(f.readline().split()[1], 16) - anchor
c = collections.Counter()
for l in f:
    a, n = l.split(); a = int(a, 16) - off
    if lo <= a < lo + sz: c[a] += int(n)
tot = sum(c.values())
d = subprocess.run(['objdump', '-d', '--no-show-raw-insn', f'--start-address={lo}', f'--stop-address={lo + sz}', E], capture_output=True, text=True).stdout
ins = [(int(m[1], 16), m[2]) for m in re.finditer(r'^\s+([0-9a-f]+):\s+(.*)$', d, re.M)]
print(F, tot, 'samples')
done = set()
sums = sorted(range(0, len(ins), W // 2), key=lambda i: -sum(c[a] for a, _ in ins[i:i + W]))
for i in sums:
    if top == 0: break
    if any(j in done for j in range(i, i + W)): continue
    done |= set(range(i, i + W)); top -= 1
    print('-- %.1f %%' % (100 * sum(c[a] for a, _ in ins[i:i + W]) / tot)); print('\n'.join(f'{a:x} {c[a]:6d} {t[:70]}' for a, t in ins[i:i + W]))
