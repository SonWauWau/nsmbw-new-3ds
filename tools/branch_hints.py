#!/usr/bin/env python3
"""Which way the game's branches go, counted on the PC, told to the 3DS compiler (2026-12-23, CIA 45).

The ARM11 has an instruction cache of 16 KB; a frame reads code from thousands of functions, and in each of them the compiler does not know which
side of a branch is the usual one. With the counts it puts the usual path in one piece and the rest behind it. Nothing else changes: the hints
(__builtin_expect_with_probability) have no effect on what the code does, whatever the numbers are.

  branch_hints.py count IN OUT        copy of IN (ppc_opt) that counts: wii_bc[n][taken]; OUT/branch_ids.txt says which branch n is
  branch_hints.py sum IDS TABLE DUMP..   adds the runs up: TABLE = "function  c0 c1 .." per function that ran (not taken / taken)
  branch_hints.py apply DIR TABLE     writes the hints into DIR/*.cpp; again: the same result. tools/ppc_opt.py does it by itself with
                                      3ds/launcher/branch_hints.txt (made by tools/branch_hints.sh; --no-hints: without)
A branch is known by its function and its place in it. A function whose number of branches is not the counted one gets no hints."""
import glob, os, re, sys

FUNC = re.compile(r'^(?:PPC_FUNC_IMPL\(__imp__|WII_FN(?:_INL)?\(\w+, )(sub_[0-9A-F]{8})\b.*\{$')
IF = re.compile(r'^(\t+)if \((.*)\) (goto loc_[0-9A-F]+;|return[^;]*;|\{ .*return[^;]*; \})$')
HEAD = '#ifndef WII_USUALLY\n#define WII_USUALLY(c, way, p) __builtin_expect_with_probability(!!(c), way, p)\n#endif\n'

def branches(lines):
    """(line, function, number of the branch in it) of every conditional jump"""
    f, k = None, 0
    for i, l in enumerate(lines):
        m = FUNC.match(l)
        if m: f, k = m[1], 0; continue
        if f and IF.match(l): yield i, f, k; k += 1

def strip(lines):
    """without earlier hints"""
    if lines and lines[0].startswith('#ifndef WII_USUALLY'): lines = lines[3:]
    return [re.sub(r'if \(WII_USUALLY\((.*), [01], [0-9.]+\)\)', r'if (\1)', l) if 'WII_USUALLY(' in l else l for l in lines]

def count(src, dst):
    os.makedirs(dst, exist_ok=True)
    n, ids = 0, []
    for p in sorted(glob.glob(src + '/*')):
        t = open(p).read()
        if p.endswith('.cpp'):
            L = strip(t.split('\n'))
            for i, f, k in branches(L):
                m = IF.match(L[i])
                L[i] = f'{m[1]}if (wii_bcount({n}, {m[2]})) {m[3]}'
                ids.append(f'{f} {k}'); n += 1
            t = '\n'.join(L)
        q = os.path.join(dst, os.path.basename(p))
        if not os.path.exists(q) or open(q).read() != t: open(q, 'w').write(t)
    open(dst + '/branch_ids.txt', 'w').write('\n'.join(ids) + '\n')
    open(dst + '/branch_count.h', 'w').write(f'''/* written by tools/branch_hints.py count */
#ifdef __cplusplus
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
/* the counts are the file $WII_BRANCHES itself: there however the program ends */
struct WiiBranchCount {{
    uint64_t (*n)[2];
    WiiBranchCount() {{
        static uint64_t none[{n}][2];
        n = none;
        const char* p = getenv("WII_BRANCHES"); const int f = p ? open(p, O_RDWR | O_CREAT | O_TRUNC, 0644) : -1;
        if (f < 0 || ftruncate(f, sizeof none)) return;
        void* m = mmap(nullptr, sizeof none, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
        if (m != MAP_FAILED) n = (uint64_t (*)[2])m;
    }}
}};
inline WiiBranchCount wii_bc;
static inline bool wii_bcount(unsigned i, bool c) {{ wii_bc.n[i][c]++; return c; }}
#endif
''')
    print(n, 'branches')

def total(ids, table, dumps):
    import array
    names = open(ids).read().split('\n')[:-1]
    s = [0] * (2 * len(names))
    for d in dumps:
        a = array.array('Q'); a.frombytes(open(d, 'rb').read())
        if len(a) != len(s): sys.exit(f'{d}: {len(a) // 2} branches, not {len(names)}')
        for i, v in enumerate(a): s[i] += v
    out, cur, row, ran = [], None, [], 0
    def end():
        if cur and any(row): out.append(cur[4:] + ' ' + ' '.join(map(str, row)))
    for i, l in enumerate(names):
        f = l.split()[0]
        if f != cur: end(); cur, row = f, []
        row += [s[2 * i], s[2 * i + 1]]; ran += s[2 * i] + s[2 * i + 1] > 0
    end()
    open(table, 'w').write(f'# Which way the branches of the game\'s functions went in {len(dumps)} runs on the PC (tools/branch_hints.sh): address, then not taken / taken of each. From his game files: private like ppc/\n' + '\n'.join(out) + '\n')
    print(len(names), 'branches,', ran, 'ran, in', len(out), 'functions')

def hint(a, b):
    """not taken a, taken b times -> (usual way, probability) or None"""
    if a + b < 8: return None
    way = int(b > a); p = max(a, b) / (a + b)
    if min(a, b) == 0: return way, '1.0'
    p = round(p * 20) / 20                       # steps of 5 %: another run gives the same text
    return way, '%.2f' % min(p, 0.99)

def load(table):
    know = {}
    for l in open(table):
        if l[0] != '#': w = l.split(); know['sub_' + w[0]] = [int(x) for x in w[1:]]
    return know

def with_hints(text, know):
    """a file's text with its hints -> (text, branches with one, functions that do not fit the counts)"""
    L = strip(text.split('\n')); by = {}; used = other = 0
    for i, f, k in branches(L): by.setdefault(f, []).append(i)
    for f, at in by.items():
        c = know.get(f)
        if not c: continue
        if len(c) != 2 * len(at): other += 1; continue
        for k, i in enumerate(at):
            h = hint(c[2 * k], c[2 * k + 1])
            if not h: continue
            m = IF.match(L[i]); L[i] = f'{m[1]}if (WII_USUALLY({m[2]}, {h[0]}, {h[1]})) {m[3]}'; used += 1
    return (HEAD if used else '') + '\n'.join(L), used, other

def apply(d, table):
    know = load(table); used = other = 0
    for p in sorted(glob.glob(d + '/*.cpp')):
        t = open(p).read(); new, u, o = with_hints(t, know); used += u; other += o
        if new != t: open(p, 'w').write(new)
    print(f'branch hints: {used} branches, {other} functions with another number of branches than counted')

if __name__ == '__main__':
    a = sys.argv[1:]
    if len(a) == 3 and a[0] == 'count': count(a[1], a[2])
    elif len(a) >= 4 and a[0] == 'sum': total(a[1], a[2], a[3:])
    elif len(a) == 3 and a[0] == 'apply': apply(a[1], a[2])
    else: sys.exit(__doc__)
