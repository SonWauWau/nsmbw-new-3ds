#!/usr/bin/env python3
"""probe_view.py DIR OUTDIR - converts the CIA 16+ GPU probe dumps (sdmc:/nsmbw/probe/*.raw) to PNG.
lcd0/lcd1: 240x400 BGR8 column-major (3DS top LCD, rotated). toptarget: 240x400 RGBA8 8x8-tiled (citro3d target, also
rotated). efb: 512x512 RGBA8 tiled. rtN_WxH: copy target WxH RGBA8 tiled. Tiled bytes are A B G R; tile rows go
bottom-up (wii_gx_tiled_offset). Private game pictures: keep them out of the repo."""
import os, re, sys
import numpy as np
import struct, zlib

def save_png(path, img):
    h, w, _ = img.shape
    raw = b''.join(b'\0' + img[y].astype(np.uint8).tobytes() for y in range(h))
    def chunk(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xFFFFFFFF)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                           chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))

def morton8(x, y):
    m = 0
    for i in range(3): m |= ((x >> i) & 1) << (2 * i) | ((y >> i) & 1) << (2 * i + 1)
    return m

def untile(b, w, h):
    a = np.frombuffer(b[:w * h * 4], np.uint8).reshape(-1, 4)
    out = np.zeros((h, w, 4), np.uint8)
    for y in range(h):
        my = h - 1 - y
        for x in range(w):
            o = ((my >> 3) * (w >> 3) + (x >> 3)) * 64 + morton8(x, my)
            out[y, x] = a[o][::-1]          # A B G R -> R G B A
    return out

def main():
    src, dst = sys.argv[1], sys.argv[2]
    os.makedirs(dst, exist_ok=True)
    for f in sorted(os.listdir(src)):
        if not f.endswith('.raw'): continue
        b = open(os.path.join(src, f), 'rb').read()
        name = f[:-4]
        if '_lcd' in name:
            a = np.frombuffer(b, np.uint8).reshape(400, 240, 3)[:, ::-1, ::-1]   # column x, rows bottom-up, BGR
            img = a.transpose(1, 0, 2)
        elif name.endswith('_toptarget'):
            img = np.rot90(untile(b, 240, 400)[..., :3], 1)
        elif name.endswith('_efb'):
            img = untile(b, 512, 512)[..., :3]
        else:
            m = re.search(r'_(\d+)x(\d+)$', name)
            if not m: continue
            img = untile(b, int(m.group(1)), int(m.group(2)))[..., :3]
        save_png(os.path.join(dst, name + '.png'), np.ascontiguousarray(img))
        print(name, img.shape, 'mean', round(float(img.mean()), 1), 'all 0x5A (copy did nothing)' if (np.asarray(img) == 0x5A).all() else '')

main()
