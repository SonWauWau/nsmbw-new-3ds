#!/usr/bin/env python3
"""tools/azahar_pc_report.py ELF build/3ds_pc_NAME.txt [--top N] [--thread T] [--hot FUNCTION] [--callers FUNCTION]
Samples of tools/azahar_prof.sh by thread and function. A thread that waits in a system call sits on the same svc instruction: those
samples are counted as waiting. --hot: the instructions of one function; --callers: who called it (LR, good for leaf functions only)."""
import sys, subprocess, bisect, collections, re, os
A = sys.argv[1:]
def opt(n, d=None):
    if n in A: i = A.index(n); v = A[i + 1]; del A[i:i + 2]; return v
    return d
top = int(opt('--top', 40)); only = opt('--thread'); hot = opt('--hot'); callers = opt('--callers')
elf, f = A
T = os.path.expanduser('~/devkitpro/devkitARM/bin/arm-none-eabi-')
S = []
for l in subprocess.run([T + 'nm', '-S', '--defined-only', '-C', elf], capture_output=True, text=True).stdout.splitlines():
    m = re.match(r'([0-9a-f]+) (?:([0-9a-f]+) )?([tTwW]) (.*)', l)
    if m and not m.group(4).startswith('$'): S.append((int(m.group(1), 16), int(m.group(2) or '0', 16), m.group(4)))
S.sort(key=lambda s: (s[0], s[1])); AD = [s[0] for s in S]
def name(a):
    i = bisect.bisect_right(AD, a) - 1
    if i < 0 or a - S[i][0] > 0x40000: return '?%x' % a
    n = S[i][2]
    return re.sub(r'^(?:__imp__|fast_)(sub_[0-9A-F]{8}).*|^(sub_[0-9A-F]{8})\(.*', lambda m: m.group(1) or m.group(2), n)
cnt = collections.defaultdict(collections.Counter); lrs = collections.Counter(); pcs = collections.Counter(); nsam = set()
svc = {}
def is_svc(pc):
    if pc not in svc: svc[pc] = name(pc).startswith('svc')
    return svc[pc]
for l in open(f):
    n, t, pc, lr, sp = l.split(); pc = int(pc, 16); lr = int(lr, 16); nsam.add(n)
    if only and t != only: continue
    fn = name(pc)
    if is_svc(pc): cnt[t]['(waiting / system call) ' + fn] += 1; continue
    cnt[t][fn] += 1
    if hot and fn == hot: pcs[pc] += 1
    if callers and fn == callers: lrs[name(lr)] += 1
N = len(nsam)
print(N, 'samples')
for t in sorted(cnt, key=lambda t: -sum(v for k, v in cnt[t].items() if k[0] != '(')):
    run = sum(v for k, v in cnt[t].items() if k[0] != '(')
    if run * 200 < N and not only: continue
    print(f'== thread {t}: in code {100 * run / N:.1f} % of the samples')
    c = 0
    for k, v in cnt[t].most_common(top + 6):
        if k[0] == '(': print(f'   {100 * v / N:5.1f} %   {k}'); continue
        c += v; print(f'  {100 * v / run:6.2f} % {100 * c / run:5.1f} %  {k}')
if hot:
    a, z = next((s[0], s[1]) for s in S if name(s[0]) == hot)
    d = subprocess.run([T + 'objdump', '-d', '--no-show-raw-insn', f'--start-address={a}', f'--stop-address={a + z}', elf], capture_output=True, text=True).stdout
    tot = sum(pcs.values())
    for m in re.finditer(r'^\s+([0-9a-f]+):\s+(.*)$', d, re.M):
        v = pcs[int(m[1], 16)]
        print(f'{m[1]} {100 * v / tot if v else 0:5.1f} {m[2][:80]}' if v else f'{m[1]}       {m[2][:80]}')
if callers:
    print('called by (LR):'); [print(f'  {v:5d} {k}') for k, v in lrs.most_common(20)]
