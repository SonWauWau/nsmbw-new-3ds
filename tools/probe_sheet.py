#!/usr/bin/env python3
"""probe_sheet.py PROBE_DIR OUT.png [FIRST] - all top-screen probe pictures (rNNNNN_lcd0.raw) on one sheet, 4 per row, in order. Private game pictures."""
import glob, os, re, struct, sys, zlib
import numpy as np
d, out = sys.argv[1], sys.argv[2]; first = int(sys.argv[3]) if len(sys.argv) > 3 else 0
fs = [(int(re.search(r'r(\d+)_', os.path.basename(f)).group(1)), f) for f in sorted(glob.glob(os.path.join(d, '*lcd0.raw')))]
fs = [(r, f) for r, f in fs if r >= first]
print('retraces, row by row:', [r for r, _ in fs])
ims = [np.rot90(np.frombuffer(open(f, 'rb').read(), np.uint8).reshape(-1, 240, 3), 1)[:, :, ::-1] for _, f in fs]     # 400 columns, or 800 (wide mode)
if any(i.shape[1] == 800 for i in ims): ims = [np.repeat(i, 2, 0) if i.shape[1] == 800 else np.repeat(np.repeat(i, 2, 0), 2, 1) for i in ims]
while len(ims) % 4: ims.append(np.zeros_like(ims[0]))
g = np.concatenate([np.concatenate(ims[i:i + 4], 1) for i in range(0, len(ims), 4)], 0)
h, w, _ = g.shape
c = lambda t, x: struct.pack('>I', len(x)) + t + x + struct.pack('>I', zlib.crc32(t + x) & 0xFFFFFFFF)
open(out, 'wb').write(b'\x89PNG\r\n\x1a\n' + c(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + c(b'IDAT', zlib.compress(b''.join(b'\0' + g[y].tobytes() for y in range(h)), 6)) + c(b'IEND', b''))
