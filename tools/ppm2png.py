#!/usr/bin/env python3
"""ppm2png.py OUT.png COLUMNS IN.ppm ... : one PNG from P6 pictures of the same size, side by side (no PIL here)."""
import sys, struct, zlib, numpy as np
def ppm(p):
    a = open(p, 'rb').read().split(b'\n', 3); w, h = map(int, a[1].split()); return np.frombuffer(a[3], np.uint8)[:w * h * 3].reshape(h, w, 3)
def png(p, g):
    h, w, _ = g.shape; c = lambda t, x: struct.pack('>I', len(x)) + t + x + struct.pack('>I', zlib.crc32(t + x) & 0xFFFFFFFF)
    open(p, 'wb').write(b'\x89PNG\r\n\x1a\n' + c(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + c(b'IDAT', zlib.compress(b''.join(b'\0' + g[y].tobytes() for y in range(h)))) + c(b'IEND', b''))
if __name__ == '__main__':
    P = [np.pad(ppm(f), ((2, 2), (2, 2), (0, 0)), constant_values=60) for f in sys.argv[3:]]; n = int(sys.argv[2])
    while len(P) % n: P.append(np.zeros_like(P[0]))
    png(sys.argv[1], np.concatenate([np.concatenate(P[i:i + n], 1) for i in range(0, len(P), n)], 0))
