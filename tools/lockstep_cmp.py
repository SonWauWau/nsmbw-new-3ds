#!/usr/bin/env python3
"""Compares two --lockstep files: first retrace whose RAM differs, and which pages (guest addresses)."""
import sys, struct
M1, M2 = 0x01E00000 // 4096, 0x03400000 // 4096
REC = 4 * (2 + M1 + M2)
a, b = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read()
n = min(len(a), len(b)) // REC; bad = 0
def addr(i): return 0x80000000 + i * 4096 if i < M1 else 0x90000000 + (i - M1) * 4096
for k in range(n):
    x, y = a[k * REC:(k + 1) * REC], b[k * REC:(k + 1) * REC]
    if x == y: continue
    p, q = struct.unpack(f'<{REC // 4}I', x), struct.unpack(f'<{REC // 4}I', y)
    d = [addr(i) for i in range(M1 + M2) if p[2 + i] != q[2 + i]]
    if bad < (int(sys.argv[3]) if len(sys.argv) > 3 else 3):
        print(f'retrace {p[0]}/{q[0]}: {len(d)} pages differ: ' + ' '.join(f'{v:08X}' for v in d[:16]))
    bad += 1
print(f'{n} samples compared ({len(a) // REC} / {len(b) // REC}), {bad} differ')
sys.exit(1 if bad or len(a) != len(b) or not n else 0)
