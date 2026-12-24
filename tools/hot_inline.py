#!/usr/bin/env python3
"""hot_inline.py PPC_DIR LIST [--check]

Switches the guest memory accesses of the functions in LIST to the hot forms (wii_mem.h PPC_*_INL / wii_*_hot:
MEM1 inline, the rest out of line; wii_ps.h wii_psq_*_inl, wii_single_to_double_bits_hot) and every other function
back to the plain out-of-line forms. Same results, different code size/speed: 3DS speed work 2026-12-13 (in 1-1 the
out-of-line helpers were ~47% of the busy time on an x86 -O2 proxy; the ~2300 functions that run at all are ~3.5 MB
of the 36 MB of ARM code).

LIST: one guest address per line (8 hex digits, as in sub_XXXXXXXX), optional count after it, '#' comments.
Deterministic for a given list (idempotent; a shorter list reverts the dropped functions). Writes only changed
files, and nothing at all if a listed function is missing from PPC_DIR (exit 1).
--check: change nothing, exit 1 if any file would change.
Run after every XenonRecomp regeneration (rerun_all.sh does).
"""
import os, re, sys

TO_INL = [
    (re.compile(r'\bPPC_LOAD_U(8|16|32|64)\('), r'PPC_LOAD_U\1_INL('),
    (re.compile(r'\bPPC_STORE_U(8|16|32|64)\('), r'PPC_STORE_U\1_INL('),
    (re.compile(r'\bwii_load_u(8|16|32|64)\('), r'wii_load_u\1_hot('),
    (re.compile(r'\bwii_store_u(8|16|32|64)\('), r'wii_store_u\1_hot('),
    (re.compile(r'\bwii_psq_load\('), 'wii_psq_load_inl('),
    (re.compile(r'\bwii_psq_store\('), 'wii_psq_store_inl('),
    (re.compile(r'\bwii_single_to_double_bits\('), 'wii_single_to_double_bits_hot('),
]
TO_PLAIN = [
    (re.compile(r'\bPPC_LOAD_U(8|16|32|64)_INL\('), r'PPC_LOAD_U\1('),
    (re.compile(r'\bPPC_STORE_U(8|16|32|64)_INL\('), r'PPC_STORE_U\1('),
    (re.compile(r'\bwii_load_u(8|16|32|64)_hot\('), r'wii_load_u\1('),
    (re.compile(r'\bwii_store_u(8|16|32|64)_hot\('), r'wii_store_u\1('),
    (re.compile(r'\bwii_psq_load_inl\('), 'wii_psq_load('),
    (re.compile(r'\bwii_psq_store_inl\('), 'wii_psq_store('),
    (re.compile(r'\bwii_single_to_double_bits_hot\('), 'wii_single_to_double_bits('),
]
START = re.compile(r'^PPC_FUNC_IMPL\(__imp__sub_([0-9A-F]{8})\) \{$')


def read_list(path):
    out = set()
    for n, line in enumerate(open(path), 1):
        line = line.split('#', 1)[0].strip()
        if not line:
            continue
        a = line.split()[0].upper()
        if not re.fullmatch(r'[0-9A-F]{8}', a):
            sys.exit(f'{path}:{n}: not a guest address: {line!r}')
        out.add(a)
    return out


def convert(text, hot, stats):
    lines = text.split('\n')
    cur = None
    for i, line in enumerate(lines):
        if cur is None:
            m = START.match(line)
            if m:
                cur = m.group(1)
                stats['seen'].add(cur)
            continue
        if line == '}':
            cur = None
            continue
        rules = TO_INL if cur in hot else TO_PLAIN
        new = line
        for rx, rep in rules:
            new, k = rx.subn(rep, new)
            if k and rules is TO_INL:
                stats['sites'] += k
        lines[i] = new
    if cur is not None:
        raise SystemExit(f'function sub_{cur}: body not closed by a line "}}"')
    return '\n'.join(lines)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    check = '--check' in sys.argv
    if len(args) != 2:
        sys.exit(__doc__)
    ppc, lst = args
    hot = read_list(lst)
    stats = {'seen': set(), 'sites': 0}
    changed = {}
    files = sorted(f for f in os.listdir(ppc) if f.endswith('.cpp'))
    for f in files:
        p = os.path.join(ppc, f)
        old = open(p).read()
        new = convert(old, hot, stats)
        if new != old:
            changed[p] = new
    missing = sorted(hot - stats['seen'])
    if missing:
        print(f'hot_inline: {len(missing)} listed functions not in {ppc} (first: sub_{missing[0]}); nothing written')
        return 1
    if check:
        print(f'hot_inline --check: {len(changed)} files would change')
        return 1 if changed else 0
    for p, new in changed.items():
        open(p, 'w').write(new)
    print(f'hot_inline: {len(hot)} functions inline ({stats["sites"]} memory access sites), '
          f'{len(stats["seen"]) - len(hot)} plain; {len(changed)} of {len(files)} files rewritten')
    return 0


if __name__ == '__main__':
    sys.exit(main())
