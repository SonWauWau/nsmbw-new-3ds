#!/usr/bin/env python3
"""Every code address the game can jump to through a pointer must be a recompiled function (or a jump table label).
Reads main.dol + private_rels (his own files) and ppc/ppc_func_mapping.cpp + switch.toml. An address counts when it stands
in a data section or is built with lis/addi, and nothing falls into it (the word before is b, blr, bctr, rfi or padding).
A miss = the game stops there one day with "indirect call to 0x... which is not a recompiled function" (level 1-4, 2026-12-23).
Also: every `lwzx ; mtctr ; bctr` is a known jump table, except the ones listed in NO_TABLE.
usage: python3 test_code_pointers.py [ppc folder]"""
import os, re, struct, sys, tomllib
R = os.path.dirname(os.path.abspath(__file__)); PPC = sys.argv[1] if len(sys.argv) > 1 else f'{R}/ppc'
NO_TABLE = {0x8024170C: 'function pointers in a table (byte writer by type), called with bctr',
            0x802DCC20: 'pointer to a virtual member function', 0x802DCC48: 'pointer to a virtual member function'}
if not (os.path.exists(f'{R}/main.dol') and os.path.exists(f'{R}/private_rels/modules.toml')):
    print('code pointer audit: skipped (no main.dol / private_rels)'); sys.exit(0)
d = open(f'{R}/main.dol', 'rb').read(); h = struct.unpack('>54I', d[:216])
sec = [(h[18 + i], d[h[i]:h[i] + h[36 + i]], i < 7) for i in range(18) if h[36 + i]]
for m in tomllib.load(open(f'{R}/private_rels/modules.toml', 'rb'))['module']:
    img = open(f"{R}/private_rels/{m['image']}", 'rb').read()
    for s in m['section']:
        if s.get('kind') in ('code', 'data') and s['size']:
            o = s['address'] - m['load_address']; sec.append((s['address'], img[o:o + s['size']], s['kind'] == 'code'))
code = {}
for a, b, c in sec:
    if c: code.update(zip(range(a, a + len(b) & ~3, 4), struct.unpack(f'>{len(b) // 4}I', b[:len(b) & ~3])))
funcs = {int(x, 16) for x in re.findall(r'\{ 0x([0-9A-F]{8}),', open(f'{PPC}/ppc_func_mapping.cpp').read())}
sw = tomllib.load(open(f'{R}/switch.toml', 'rb'))['switch']
labels = {l for t in sw for l in t['labels']}; tables = {t['base'] for t in sw}
seen = {}
for a, b, c in sec:
    w = struct.unpack(f'>{len(b) // 4}I', b[:len(b) & ~3]); hi = {}
    for k, v in enumerate(w):
        if not c:
            if v in code: seen.setdefault(v, a + 4 * k)
            continue
        op, rd, ra, im = v >> 26, v >> 21 & 31, v >> 16 & 31, (v & 0xFFFF ^ 0x8000) - 0x8000
        if v == 0x4E800020: hi = {}
        elif op == 15:
            if ra: hi.pop(rd, None)
            else: hi[rd] = im << 16 & 0xFFFFFFFF
        elif op == 14 and ra in hi and ra:
            t = hi[ra] + im & 0xFFFFFFFF
            if t in code: seen.setdefault(t, a + 4 * k)
            if rd == ra: hi.pop(ra)
ends = lambda p: p in (0, 0x4E800020, 0x4E800420, 0x4C000064) or (p >> 26 == 18 and not p & 1)
bad = [(t, at) for t, at in sorted(seen.items()) if t not in funcs and t not in labels and code[t] and ends(code.get(t - 4, 1))]
for t, at in bad: print(f'FAIL {t:08X} (pointer at {at:08X}) is no recompiled function')
open_ = []
for a, v in code.items():
    if v != 0x4E800420 or a in tables: continue
    k = next((x for x in range(a - 4, a - 44, -4) if code.get(x, 0) & 0xFC1FFFFF == 0x7C0903A6), None)      # mtctr rX
    if k is None: continue
    rx = code[k] >> 21 & 31
    for x in range(k - 4, k - 44, -4):
        i = code.get(x, 0)
        if i >> 26 == 31 and i >> 1 & 0x3FF == 23 and i >> 21 & 31 == rx: open_.append(a); break
        if i >> 26 in (32, 33, 14, 15) and i >> 21 & 31 == rx or ends(i): break
new = [a for a in open_ if a not in NO_TABLE]
for a in new: print(f'FAIL bctr at {a:08X} jumps through a table that switch.toml does not have')
print(f'code pointer audit: {len(seen)} pointers into code, {len(bad)} without a function; {len(tables)} jump tables, {len(open_)} table jumps left open ({len(new)} unexpected)')
sys.exit(1 if bad or new or len(seen) < 1000 or len(open_) != len(NO_TABLE) else 0)
