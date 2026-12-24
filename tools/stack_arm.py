#!/usr/bin/env python3
"""stack_arm.py SU_TSV CHAIN [--per-call BYTES]: 3DS host stack estimate for the deepest guest call chain.
SU_TSV: measure_arm_size.py --devkitarm --all --stack-usage (devkitARM -O2 frame sizes, no call tracing).
CHAIN: build/deepest_chain.txt from the launcher (deepest guest call stack of a run, outermost first).
Sums the ARM frame of every function on the chain. A function with no entry was inlined or not compiled: counted
0 and listed. --per-call adds BYTES per frame for what -fstack-usage does not see (call return path, the weak
sub_X wrapper if it is not a pure tail call); default 8.
Prints the sum, the biggest frames on the chain, and the biggest frame of any function (a bound for chains this
run did not reach). Not covered: HLE host frames (nsmbw_hle / wii_* C code) between guest frames."""
import argparse, collections


def load_su(path):
    su = {}
    for line in open(path):
        name, size, kind = line.rstrip('\n').split('\t')
        if int(size) >= su.get(name, (0, ''))[0]:
            su[name] = (int(size), kind)
    return su


def chain_cost(su, chain, per_call=8):
    total, missing, frames = 0, [], []
    for fn in chain:
        size, kind = su.get(fn, (None, ''))
        if size is None:
            missing.append(fn)
            size = 0
        frames.append((size, fn, kind))
        total += size + per_call
    return total, missing, frames


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('su'); ap.add_argument('chain')
    ap.add_argument('--per-call', type=int, default=8)
    a = ap.parse_args()
    su = load_su(a.su)
    chain = [l.strip() for l in open(a.chain) if l.strip()]
    total, missing, frames = chain_cost(su, chain, a.per_call)
    dyn = [f for f in frames if f[2].startswith('dynamic')]
    print(f'chain: {len(chain)} guest frames, ARM stack {total} bytes ({total / 1024:.1f} KB) '
          f'incl. {a.per_call} B/call; {len(missing)} without an entry (inlined?), {len(dyn)} dynamic')
    for size, fn, kind in sorted(frames, reverse=True)[:5]:
        print(f'  {size:6d} B  {fn}  {kind}')
    imp = [(s, n, k) for n, (s, k) in su.items() if n.startswith('__imp__')]
    imp.sort(reverse=True)
    hist = collections.Counter(min(s // 256, 8) for s, _, _ in imp)
    print(f'all {len(imp)} recompiled functions: biggest frames ' +
          ', '.join(f'{n[7:]} {s} B' for s, n, _ in imp[:3]) +
          '; frames >= 2 KB: %d' % sum(1 for s, _, _ in imp if s >= 2048))
    print('  frame size histogram (256 B buckets, last = 2 KB+): ' + ' '.join(str(hist[i]) for i in range(9)))


if __name__ == '__main__':
    main()
