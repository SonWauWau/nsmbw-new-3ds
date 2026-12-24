#!/usr/bin/env python3
"""cia_code.py CIA ELF: checks that the CIA's ExeFS .code is exactly the ELF's text / ro / data (what the
system loads at 0x00100000). Exit 1 on any difference.

Why (2026-12-12): the first nsmbw.cia crashed in Azahar with "Undefined Instruction" at PC 0x00100000. The ExeFS
.code was LZ-compressed (rsf EnableCompress: true) to 16,864,404 bytes = 0x1015494, but the compression footer
stores the compressed length in 24 bits: makerom wrote 0x015494 without a warning, so only the last 87 KB were
decoded and the code at 0x00100000 was garbage. Fix: EnableCompress: false in 3ds/launcher/nsmbw.rsf.

Layouts FROM MEMORY of 3dbrew (CIA, NCCH, ExHeader, ExeFS) and ctrtool's backward LZ; the decoder reproduces
memtest.elf from memtest.cia byte for byte (memtest ran in wauwau's Azahar), which is the cross-check.
  exheader +0x0D bit0: .code compressed; +0x10/+0x20/+0x30: text/ro/data (address, pages, size).
  ExeFS: 10 x (name[8], offset, size), data at +0x200. LZ footer: u32 (header len << 24 | compressed len), u32 extra."""
import struct, sys

def align(x, a=64): return (x + a - 1) & ~(a - 1)

def blz_decode(c):
    bt, extra = struct.unpack_from('<II', c, len(c) - 8)
    hdr, enc = bt >> 24, bt & 0xFFFFFF
    out = bytearray(c) + bytearray(extra)
    src, dst, end = len(c) - hdr, len(out), len(c) - enc
    while src > end:
        src -= 1; fl = out[src]
        for _ in range(8):
            if src <= end: break
            if fl & 0x80:
                src -= 2; s = out[src] | out[src + 1] << 8
                n, disp = (s >> 12) + 3, (s & 0xFFF) + 3
                for _ in range(n):
                    dst -= 1; out[dst] = out[dst + disp]
            else:
                src -= 1; dst -= 1; out[dst] = out[src]
            fl = (fl << 1) & 0xFF
    return bytes(out)

def cia_code(path):
    d = open(path, 'rb').read()
    hdr, _t, _v, cert, tik, tmd, _m, _c = struct.unpack_from('<IHHIIIIQ', d, 0)
    off = align(hdr) + align(cert) + align(tik) + align(tmd)
    if d[off + 0x100:off + 0x104] != b'NCCH': raise SystemExit(f'{path}: no NCCH at {off:#x}')
    ex = off + 0x200
    compressed = d[ex + 0x0D] & 1
    segs = [struct.unpack_from('<III', d, ex + 0x10 + i * 0x10) for i in range(3)]   # (addr, pages, size)
    exefs_off, _ = struct.unpack_from('<II', d, off + 0x1A0)
    e = off + exefs_off * 0x200
    for i in range(10):
        name, fo, fs = struct.unpack_from('<8sII', d, e + i * 16)
        if name.rstrip(b'\0') == b'.code':
            return compressed, segs, d[e + 0x200 + fo:e + 0x200 + fo + fs]
    raise SystemExit(f'{path}: no .code in the ExeFS')

def elf_segments(path):
    d = open(path, 'rb').read()
    if d[:4] != b'\x7fELF': raise SystemExit(f'{path}: not an ELF')
    phoff, = struct.unpack_from('<I', d, 0x1C); phentsize, phnum = struct.unpack_from('<HH', d, 0x2A)
    out = []
    for i in range(phnum):
        typ, o, va, _pa, fsz, _msz, _fl, _al = struct.unpack_from('<8I', d, phoff + i * phentsize)
        if typ == 1: out.append((va, d[o:o + fsz]))
    return out

def check(cia, elf):
    """list of problems (empty = .code is the ELF)"""
    compressed, segs, code = cia_code(cia)
    bad = []
    if compressed:
        if len(code) > 0xFFFFFF:
            bad.append(f'compressed .code is {len(code):#x} bytes: over the 24-bit LZ footer length (0xFFFFFF), it cannot decode')
            return bad
        code = blz_decode(code)
    pos = 0
    for (addr, pages, size), (va, data) in zip(segs, elf_segments(elf)):
        if addr != va: bad.append(f'segment at {addr:#x} in the exheader, {va:#x} in the ELF')
        got = code[pos:pos + len(data)]
        if got != data:
            first = next((i for i in range(min(len(got), len(data))) if got[i] != data[i]), min(len(got), len(data)))
            bad.append(f'segment {va:#x}: .code differs from the ELF at +{first:#x} ({len(got):#x} of {len(data):#x} bytes present)')
        pos += pages * 0x1000
    return bad

if __name__ == '__main__':
    problems = check(sys.argv[1], sys.argv[2])
    for p in problems: print('FAIL:', p)
    if problems: sys.exit(1)
    c, _s, code = cia_code(sys.argv[1])
    print(f'ok: {sys.argv[1]} .code ({"compressed" if c else "stored"}, {len(code)} bytes) is the ELF\'s text/ro/data')
