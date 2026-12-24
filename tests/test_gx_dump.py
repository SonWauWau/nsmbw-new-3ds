#!/usr/bin/env python3
"""Tests gx_dump.py (reader of wii_launcher --gx-dump) on a synthetic dump. Checks the file format the launcher
writes and the decoder against my reading of the GX FIFO format (not against Dolphin)."""
import os, struct, subprocess, sys, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gx_dump

OK = BAD = 0
def check(c, m):
    global OK, BAD
    if c: OK += 1
    else: BAD += 1; print('FAIL', m)

def rec(t, frame, addr, body): return struct.pack('>4I', t, frame, addr, len(body)) + body
def cp(reg, v): return bytes([0x08, reg]) + struct.pack('>I', v)
def bp(reg, v): return bytes([0x61]) + struct.pack('>I', (reg << 24) | v)
def xf(addr, vals): return bytes([0x10]) + struct.pack('>I', ((len(vals) - 1) << 16) | addr) + b''.join(struct.pack('>I', v) for v in vals)

# vertex format 1: position xyz f32 direct (12), color0 RGBA8888 direct (4), tex0 st f32 direct (8) = 24 bytes
VCD_LO = (1 << 9) | (1 << 13)
VCD_HI = 1
VAT_A = 1 | (4 << 1) | (5 << 14) | (1 << 21) | (4 << 22)
# vertex format 2 (inside the list): position index16 (2) + pos matrix index (1) = 3 bytes
LIST_ADDR = 0x80500000
lst = cp(0x50, (3 << 9) | 1) + cp(0x60, 0) + cp(0x72, 0) + bytes([0x90 | 2]) + struct.pack('>H', 3) + bytes(9)
lst += bytes(64 - len(lst))

stream = (bytes(3) + cp(0x50, VCD_LO) + cp(0x60, VCD_HI) + cp(0x71, VAT_A) + bp(0x22, 0x606)
          + xf(0x0000, [0x3F800000] * 12)
          + bytes([0x98 | 1]) + struct.pack('>H', 2) + bytes(48)          # tristrip, vat 1, 2 vertices of 24
          + bytes([0x40]) + struct.pack('>2I', LIST_ADDR & 0x3FFFFFFF, 64) + bytes([0x48]))
split = 20                                                                    # cut inside the XF load
data = b'WIIGXDMP' + struct.pack('>I', 1) + rec(1, 0, 0, stream[:split]) + rec(2, 0, LIST_ADDR, lst) + rec(1, 1, 0, stream[split:])

d = gx_dump.Dump(data)
check(len(d.records) == 3 and d.records[1][2] == LIST_ADDR and d.lists[LIST_ADDR & 0x3FFFFFFF] == lst, 'records + list index')

s = gx_dump.CPState(); s.load(0x50, VCD_LO); s.load(0x60, VCD_HI); s.load(0x71, VAT_A)
check(s.vertex_size(1) == 24, f'vertex size direct: {s.vertex_size(1)}')
s.load(0x60, 0); s.load(0x50, (3 << 9) | 1); check(s.vertex_size(2) == 3, 'vertex size index16 + matrix index')
s.load(0x50, 2 << 11); s.load(0x70, (1 << 9) | (1 << 31)); check(s.vertex_size(0) == 3, 'NBT index8 with NORMALINDEX3: 3 indices')
s.load(0x70, 1 << 9); check(s.vertex_size(0) == 1, 'NBT index8 without NORMALINDEX3: 1 index')

with tempfile.TemporaryDirectory() as t:
    p = os.path.join(t, 'gx.bin'); open(p, 'wb').write(data)
    r = subprocess.run([sys.executable, '-I', 'gx_dump.py', p, '--decode'], capture_output=True, text=True,
                       cwd=os.path.dirname(os.path.abspath(__file__)))
    out = r.stdout
    check(r.returncode == 0, 'decode rc ' + r.stderr)
    check(f'GP stream: {len(stream)} bytes, {len(stream)} decoded' in out, 'stream joined across records and fully decoded')
    check('NOP x3' in out and 'CP   reg 0x50 = 0x00002200' in out and 'BP   reg 0x22 = 0x000606' in out, 'NOP/CP/BP lines')
    check('XF   addr 0x0000 x12' in out, 'XF load straddling two records')
    check('DRAW TRISTRIP vat 1 x2 vertices of 24 bytes' in out, 'draw sized from VCD/VAT')
    check('CALL display list 0x00500000 size 0x40' in out and 'DRAW TRIANGLES vat 2 x3 vertices of 3 bytes' in out, 'call followed into the list')
    check('INVALIDATE vertex cache' in out, 'command after the call')
    check('frame     0  list    addr 0x80500000  64 bytes' in out, 'record listing')

    open(p, 'wb').write(b'WIIGXDMP' + struct.pack('>I', 1) + rec(1, 0, 0, bp(0x22, 1) + bytes([0xEE, 1, 2])))
    r = subprocess.run([sys.executable, '-I', 'gx_dump.py', p, '--decode'], capture_output=True, text=True,
                       cwd=os.path.dirname(os.path.abspath(__file__)))
    check(r.returncode == 2 and 'STOP: unknown or truncated opcode 0xEE' in r.stdout and '(stopped)' in r.stdout, 'unknown opcode stops loudly')

for bad, why in ((b'NOTADUMP' + bytes(4), 'magic'), (b'WIIGXDMP' + struct.pack('>I', 2), 'version'),
                 (b'WIIGXDMP' + struct.pack('>I', 1) + struct.pack('>4I', 1, 0, 0, 99) + b'x', 'truncated')):
    try: gx_dump.Dump(bad); check(False, 'accepted bad file: ' + why)
    except ValueError: check(True, why)

print(f'gx_dump tests: {OK} passed, {BAD} failed')
sys.exit(1 if BAD else 0)
