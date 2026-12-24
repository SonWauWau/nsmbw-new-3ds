#!/usr/bin/env python3
"""Makes a COPY of a save folder with stages marked as cleared, to look at the world map with open paths (test data, private).
usage: save_clear.py SRC_SAVES DST_SAVES WORLD-STAGE[:HEX] ...      e.g. 1-1 1-2:33   (default flags 0x17 = 3 star coins + normal goal)
wiimj2d.sav: header 0x6A0 bytes, then 6 blocks of 0x980 (3 files, 3 backups); each ends with the CRC32 of what is before it (header: without the magic).
In a block: u32 stage[10 worlds][42 stages] from 0x6C. Flags: 1 2 4 = star coins, 0x10 = normal goal, 0x20 = secret goal."""
import sys, os, shutil, struct, zlib
src, dst, todo = sys.argv[1], sys.argv[2], sys.argv[3:]
F = 'title/00010000/534d4e45/data/wiimj2d.sav'
if os.path.exists(dst): sys.exit(f'{dst} is there already')
shutil.copytree(src, dst)
b = bytearray(open(os.path.join(dst, F), 'rb').read())
assert len(b) == 0x6A0 + 6 * 0x980 and b[:4] == b'SMNE'
blocks = [(4, 0x69C)] + [(0x6A0 + i * 0x980, 0x980) for i in range(6)]
for a, n in blocks: assert zlib.crc32(b[a:a + n - 4]) == struct.unpack('>I', b[a + n - 4:a + n])[0], hex(a)
for i in (0, 3):                                      # file 1 and its backup
    a = 0x6A0 + i * 0x980
    if i == 3 and b[a + 2]: continue                  # empty backup: leave it
    for t in todo:
        name, _, fl = t.partition(':'); w, s = (int(x) - 1 for x in name.split('-'))
        struct.pack_into('>I', b, a + 0x6C + 4 * (42 * w + s), int(fl or '17', 16))
    struct.pack_into('>I', b, a + 0x97C, zlib.crc32(b[a:a + 0x97C]))
open(os.path.join(dst, F), 'wb').write(b); print('ok', dst, todo)
