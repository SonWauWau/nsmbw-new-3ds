#!/usr/bin/env python3
"""Test copy of the disc folder (links, no game data copied) in which two files have changed places, e.g. to walk into level 1-4
with a script that only knows the way to 1-1.   usage: disc_swap.py private_disc build/disc_14 Stage/01-01.arc Stage/01-04.arc
The FST entries (offset, size) are swapped too: the game sees file A with the content, offset and size of B."""
import os, struct, sys
src, dst, a, b = sys.argv[1:5]; src = os.path.abspath(src)
if os.path.exists(dst): sys.exit(f'{dst} is there already')
fst = bytearray(open(f'{src}/sys/fst.bin', 'rb').read()); n = struct.unpack('>I', fst[8:12])[0]; names = fst[12 * n:]
ent, stack = {}, [(n, '')]
for i in range(1, n):
    while i >= stack[-1][0]: stack.pop()
    t, off, size = struct.unpack('>III', fst[12 * i:12 * i + 12]); s = t & 0xFFFFFF; name = names[s:names.index(0, s)].decode()
    if t >> 24: stack.append((size, stack[-1][1] + name + '/'))
    else: ent[stack[-1][1] + name] = i
ia, ib = ent[a], ent[b]
fst[12 * ia + 4:12 * ia + 12], fst[12 * ib + 4:12 * ib + 12] = fst[12 * ib + 4:12 * ib + 12], fst[12 * ia + 4:12 * ia + 12]
for d, _, fs in os.walk(src):
    r = os.path.relpath(d, src); os.makedirs(f'{dst}/{r}', exist_ok=True)
    for f in fs: os.symlink(f'{d}/{f}', f'{dst}/{r}/{f}')
for x, y in ((a, b), (b, a)): os.unlink(f'{dst}/files/{x}'); os.symlink(f'{src}/files/{y}', f'{dst}/files/{x}')
os.unlink(f'{dst}/sys/fst.bin'); open(f'{dst}/sys/fst.bin', 'wb').write(fst); print('ok', dst, a, '<->', b)
