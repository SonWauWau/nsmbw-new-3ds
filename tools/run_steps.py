#!/usr/bin/env python3
"""Runs the steps run_all_tests.sh collected (chain TAB name TAB command per line): chain "first" alone, then all chains side by side
(steps of one chain in order: they share files). Prints every step's output in the listed order; exit 1 if any step failed.
JOBS=1 = one after the other."""
import sys, os, subprocess, time
from concurrent.futures import ThreadPoolExecutor
S = [l.rstrip('\n').split('\t', 2) for l in open(sys.argv[1])]
R = [None] * len(S)
def chain(ix):
    bad = False
    for i in ix:
        if bad: R[i] = (None, '(not run: an earlier step of its group failed)\n', 0); continue
        t = time.time(); p = subprocess.run(['sh', '-c', S[i][2]], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        R[i] = (p.returncode, p.stdout.decode(errors='replace'), time.time() - t); bad = p.returncode != 0
C = {}
for i, (c, n, k) in enumerate(S): C.setdefault(c or f'#{i}', []).append(i)
t0 = time.time()
if 'first' in C: chain(C.pop('first'))
jobs = int(os.environ.get('JOBS') or max(2, (os.cpu_count() or 4) // 2))
with ThreadPoolExecutor(jobs) as ex: list(ex.map(chain, C.values()))
bad = []
for (c, n, k), (rc, out, dt) in zip(S, R):
    print(f'== {n}  ({dt:.1f} s)'); print(out, end='')
    if rc != 0: print(f'SUITE FAILED: {k}'); bad.append(n)
print(f'{len(S)} steps, {time.time() - t0:.0f} s, {jobs} groups at a time')
if bad: print('FAILED: ' + '; '.join(bad)); sys.exit(1)
print('ALL SUITES PASSED')
