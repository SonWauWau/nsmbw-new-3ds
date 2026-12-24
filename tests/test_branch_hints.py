#!/usr/bin/env python3
"""tools/branch_hints.py on a made-up file: counting changes nothing but the counts, the counts are right however the program ends, the hints
say what was counted, a function that does not fit gets none, applying twice = once, and taking them out gives the file back. If ppc_opt/ is
there: without its hints it is what ppc_opt.py --no-hints writes (test_ppc_opt.sh compares it with them)."""
import os, re, subprocess, sys, tempfile
sys.path.insert(0, 'tools')
import branch_hints as B
bad = 0
def check(ok, what):
    global bad
    if not ok: bad += 1; print('FAIL:', what)
SRC = '''#include "shared.h"

PPC_FUNC_IMPL(__imp__sub_80001000) {
\tPPC_FUNC_PROLOGUE();
\tint i = 0;
loc_80001004:
\ti++;
\tif (i % 10 == 0) goto loc_80001010;
\tx += 1;
loc_80001010:
\tif (i < 100) goto loc_80001004;
\tif (i == 5) { x = 7; return; }
\tif (i == 5) return;
\tif (x > 1e30f) x = 0;
\tif (!(i == (100))) goto loc_80001004;
}

WII_FN(uint32_t, sub_80001800, (uint32_t r3, uint32_t r4)) {
\tif (r3 > 5) return r3;
\tif (r3 == 2) { x++; return r3; }
\treturn r4;
}
WII_CTX_ENTRY(sub_80001800) { fast_sub_80001800(1, 2); }

PPC_FUNC_IMPL(__imp__sub_80002000) {
\tfor (unsigned k = 0; k < 10; k++) x += fast_sub_80001800(k, 0);
\tif (x > 3) goto loc_80002010;
\tx = 0;
loc_80002010:
\tx *= 2;
}

PPC_FUNC_IMPL(__imp__sub_80003000) {
\tif (x == 3) return;
\tx = 1;
}
'''
MAIN = '''#include "a.cpp"
#include <unistd.h>
int main() { sub_80001000(); sub_80001000(); for (int i = 0; i < 20; i++) sub_80002000(); printf("%ld\\n", x); fflush(stdout); _exit(3); }
'''
SHARED = '''#pragma once
#include <cstdio>
#define PPC_FUNC_PROLOGUE() (void)0
#define PPC_FUNC_IMPL(n) static void n()
#define WII_FN(t, n, p) static t fast_##n p
#define WII_CTX_ENTRY(n) static void __imp__##n()
#include <cstdint>
static long x;
'''
def run(d, inc, env={}):
    m = MAIN.replace('sub_', '__imp__sub_')
    open(d + '/main.cc', 'w').write(m)
    r = subprocess.run(['g++', '-std=c++20', '-O1', '-w', '-I', d, '-I', inc] + (['-include', d + '/branch_count.h'] if env else []) + [d + '/main.cc', '-o', d + '/t'], capture_output=True, text=True)
    if r.returncode: print(r.stderr[:600]); return None
    r = subprocess.run([d + '/t'], capture_output=True, text=True, env={**os.environ, **env}); return r.returncode, r.stdout
with tempfile.TemporaryDirectory() as t:
    a, c = t + '/in', t + '/cnt'; os.mkdir(a)
    open(a + '/a.cpp', 'w').write(SRC); open(a + '/shared.h', 'w').write(SHARED)
    B.count(a, c)
    plain, counted = run(a, a), run(c, c, {'WII_BRANCHES': t + '/d'})
    check(plain is not None and plain == counted and plain[0] == 3, f'the counting copy does the same: {plain} {counted}')
    ids = open(c + '/branch_ids.txt').read().split('\n')[:-1]
    check(ids == [f'sub_80001000 {k}' for k in range(5)] + ['sub_80001800 0', 'sub_80001800 1', 'sub_80002000 0', 'sub_80003000 0'], f'branches: {ids}')
    B.total(c + '/branch_ids.txt', t + '/table', [t + '/d', t + '/d'])
    rows = [l for l in open(t + '/table') if l[0] != '#']
    check(rows[0].split() == '80001000 360 40 4 396 4 0 4 0 4 0'.split(), f'counts: {rows[0]}')
    check(rows[1].split() == '80001800 240 160 200 40'.split(), f'a function with parameters: {rows[1]}')
    check(len(rows) == 3 and rows[2].startswith('80002000 '), f'only what ran: {rows}')
    n = [int(v) for v in rows[2].split()[1:]]; check(sum(n) == 40, f'counts of the second: {n}')
    B.apply(a, t + '/table'); h1 = open(a + '/a.cpp').read(); B.apply(a, t + '/table')
    check(open(a + '/a.cpp').read() == h1, 'applied twice is another file')
    L = [l.strip() for l in h1.split('\n') if 'if (' in l]
    check(L[0] == 'if (WII_USUALLY(i % 10 == 0, 0, 0.90)) goto loc_80001010;' and L[1] == 'if (WII_USUALLY(i < 100, 1, 0.99)) goto loc_80001004;', f'hints: {L[:2]}')
    check(L[2] == 'if (i == 5) { x = 7; return; }' and L[4] == 'if (x > 1e30f) x = 0;', f'seen too seldom, no jump: {L[2]} {L[4]}')
    check(L[-1] == 'if (x == 3) return;', f'never ran: {L[-1]}')
    check(run(a, a) == plain, 'the file with hints does the same')
    check('\n'.join(B.strip(h1.split('\n'))) == SRC, 'without the hints it is the file')
    # another branch in a function: its counts are for another code
    new, used, other = B.with_hints(SRC.replace('\ti++;\n', '\ti++;\n\tif (i == 77) goto loc_80001010;\n'), B.load(t + '/table'))
    check(other == 1 and new.count('WII_USUALLY(') == 3 + new.count('#define WII_USUALLY('), f'does not fit: {used} {other}')
    for (x, y), want in {(0, 100): (1, '1.0'), (100, 0): (0, '1.0'), (3, 4): None, (4, 4): (0, '0.50'), (1, 9999): (1, '0.99'), (30, 70): (1, '0.70')}.items(): check(B.hint(x, y) == want, f'hint({x}, {y}) = {B.hint(x, y)}')
hints = 0
if os.path.exists('3ds/launcher/branch_hints.txt') and os.path.isdir('ppc_opt'):
    know = B.load('3ds/launcher/branch_hints.txt')
    for p in sorted(os.listdir('ppc_opt'))[:400]:
        if not p.endswith('.cpp'): continue
        s = open('ppc_opt/' + p).read(); new, used, other = B.with_hints(s, know); hints += used
        check(new == s and not other, f'ppc_opt/{p} does not have the hints of 3ds/launcher/branch_hints.txt')
    check(hints > 20000, f'only {hints} hints in ppc_opt/')
print(f'branch hints: {hints} in ppc_opt/, {"FAILED " + str(bad) if bad else "all right"}')
sys.exit(bad > 0)
