#!/usr/bin/env python3
"""cia_romfs_check.py CIA DIR - every file in the CIA's RomFS against DIR: same names, same bytes (build_3ds.sh FULL=1; not encrypted)."""
import mmap, os, struct, sys
f = open(sys.argv[1], 'rb'); m = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ); root = sys.argv[2]
u = lambda o: struct.unpack_from('<I', m, o)[0]
al = lambda v, a: (v + a - 1) // a * a
h, cert, tik, tmd = u(0), u(8), u(12), u(16)
n = al(al(al(al(h, 64) + cert, 64) + tik, 64) + tmd, 64)
assert m[n + 0x100:n + 0x104] == b'NCCH', 'no NCCH'
r = n + u(n + 0x1B0) * 0x200; assert m[r:r + 4] == b'IVFC', 'no RomFS'
l3 = r + al(0x60 + u(r + 8), 1 << u(r + 0x4C)); hl, _, _, do, _, _, _, fo, _, data = struct.unpack_from('<10I', m, l3); assert hl == 0x28, 'level 3 header'
name = lambda o, k: m[o:o + k].decode('utf-16le')
bad = 0; seen = set(); size = 0
def walk(d, path):
    global bad, size
    _, sib, child, file, _, _ = struct.unpack_from('<6I', m, l3 + do + d)
    while file != 0xFFFFFFFF:
        o = l3 + fo + file; _, nxt, off, sz, _, nl = struct.unpack_from('<IIQQII', m, o); p = path + name(o + 32, nl); seen.add(p); size += sz
        q = os.path.join(root, p); a = open(q, 'rb').read() if os.path.isfile(q) else None
        if a is None or a != m[l3 + data + off:l3 + data + off + sz]: bad += 1; print('differs:', p)
        file = nxt
    while child != 0xFFFFFFFF:
        o = l3 + do + child; walk(child, path + name(o + 24, u(o + 20)) + '/'); child = u(o + 4)
walk(0, '')
want = {os.path.relpath(os.path.join(a, x), root) for a, _, c in os.walk(root) for x in c}
for p in sorted(want - seen)[:9]: print('not in the CIA:', p)
print(f'{len(seen)} files, {size / 1048576:.0f} MB in the CIA, {bad} different, {len(want - seen)} missing')
sys.exit(bool(bad or want - seen))
