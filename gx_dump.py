#!/usr/bin/env python3
"""gx_dump.py - inspect a --gx-dump file written by wii_launcher (GX write-gather pipe sink, wii_gxfifo.h).

  python3 gx_dump.py build/gx_dump.bin              records: type, frame, guest address, length
  python3 gx_dump.py build/gx_dump.bin --decode     + every GX command of the GP stream (all stream records joined:
                                                     records are cut at VI retraces, commands can straddle them);
                                                     GXCallDisplayList (0x40) is followed into recorded list bytes
  python3 gx_dump.py build/gx_dump.bin --lists      + decode each display list on its own. Best effort: the vertex
                                                     format (CP VCD/VAT) is whatever the game set before calling the
                                                     list, unknown here, so draws inside may desync.
Display lists are recorded at the address they were built at; a game that copies them afterwards (NSMBW 0x802C2700
builds 18 lists in a stack buffer and copies each) calls them at another address: "(list not in the dump)".

File: b"WIIGXDMP", u32 version (1), then records {u32 type (1 = GP stream bytes, 2 = display list),
u32 frame, u32 guest address (0 for stream), u32 length, bytes}, all big-endian.

Command decoding follows the GX FIFO format from memory (opcodes, CP VCD/VAT bit layouts, vertex sizes, XF length
field). It is a starting point for the citro3d layer, not verified against Dolphin: an opcode it does not know
stops the decode of that record loudly with its offset.
"""
import struct, sys

class Dump:
    def __init__(self, data, allow_truncated_tail=False):
        """allow_truncated_tail: drop a cut-off LAST record (a --timeout stop can land mid-write) and set
        self.truncated_tail to its offset instead of refusing the file."""
        self.truncated_tail = None
        if data[:8] != b'WIIGXDMP': raise ValueError('not a WIIGXDMP file')
        self.version = struct.unpack('>I', data[8:12])[0]
        if self.version != 1: raise ValueError(f'unsupported version {self.version}')
        self.records, o = [], 12
        while o < len(data):
            if o + 16 > len(data) or o + 16 + struct.unpack('>I', data[o + 12:o + 16])[0] > len(data):
                if allow_truncated_tail: self.truncated_tail = o; break
                if o + 16 > len(data): raise ValueError(f'truncated record header at {o}')
                raise ValueError(f'truncated record at {o} (needs {struct.unpack(">I", data[o + 12:o + 16])[0]} bytes)')
            t, frame, addr, n = struct.unpack('>4I', data[o:o + 16])
            self.records.append((t, frame, addr, data[o + 16:o + 16 + n]))
            o += 16 + n
        self.lists = {addr & 0x3FFFFFFF: body for t, _, addr, body in self.records if t == 2}

COMP = {0: 1, 1: 1, 2: 2, 3: 2, 4: 4}               # u8 s8 u16 s16 f32
COLOR = {0: 2, 1: 3, 2: 4, 3: 2, 4: 3, 5: 4}        # 565 888 888x 4444 6666 8888
DRAW = {0x80: 'QUADS', 0x88: 'QUADS2', 0x90: 'TRIANGLES', 0x98: 'TRISTRIP', 0xA0: 'TRIFAN',
        0xA8: 'LINES', 0xB0: 'LINESTRIP', 0xB8: 'POINTS'}

def bits(v, lo, n): return (v >> lo) & ((1 << n) - 1)

class CPState:
    def __init__(self): self.vcd_lo = self.vcd_hi = 0; self.vat = [[0, 0, 0] for _ in range(8)]
    def load(self, reg, val):
        if reg == 0x50: self.vcd_lo = val
        elif reg == 0x60: self.vcd_hi = val
        elif 0x70 <= reg < 0x78: self.vat[reg - 0x70][0] = val
        elif 0x80 <= reg < 0x88: self.vat[reg - 0x80][1] = val
        elif 0x90 <= reg < 0x98: self.vat[reg - 0x90][2] = val
    def vertex_size(self, fmt):
        a, b, c = self.vat[fmt]; lo, hi = self.vcd_lo, self.vcd_hi
        size = bits(lo, 0, 1) + sum(bits(lo, 1 + i, 1) for i in range(8))          # matrix indices, 1 byte each
        def attr(desc, direct):
            return 0 if desc == 0 else direct if desc == 1 else desc - 1          # 2 = index8 (1), 3 = index16 (2)
        size += attr(bits(lo, 9, 2), (3 if bits(a, 0, 1) else 2) * COMP.get(bits(a, 1, 3), 0))
        nd = bits(lo, 11, 2)
        if nd:
            n = 9 if bits(a, 9, 1) else 3
            if nd == 1: size += n * COMP.get(bits(a, 10, 3), 0)
            else: size += (nd - 1) * (3 if (n == 9 and bits(a, 31, 1)) else 1)
        size += attr(bits(lo, 13, 2), COLOR.get(bits(a, 14, 3), 0))
        size += attr(bits(lo, 15, 2), COLOR.get(bits(a, 18, 3), 0))
        tex = [(bits(a, 21, 1), bits(a, 22, 3)), (bits(b, 0, 1), bits(b, 1, 3)), (bits(b, 9, 1), bits(b, 10, 3)),
               (bits(b, 18, 1), bits(b, 19, 3)), (bits(b, 27, 1), bits(b, 28, 3)), (bits(c, 5, 1), bits(c, 6, 3)),
               (bits(c, 14, 1), bits(c, 15, 3)), (bits(c, 23, 1), bits(c, 24, 3))]
        for i, (el, f) in enumerate(tex):
            size += attr(bits(hi, 2 * i, 2), (2 if el else 1) * COMP.get(f, 0))
        return size

def decode(buf, cp, lists, out, indent='', depth=0):
    """Decodes GX commands in buf; returns the number of bytes decoded (stops at an unknown opcode)."""
    o, nops = 0, 0
    def flush_nops():
        nonlocal nops
        if nops: out.append(f'{indent}{o - nops:06X}  NOP x{nops}'); nops = 0
    while o < len(buf):
        op = buf[o]
        if op == 0x00: nops += 1; o += 1; continue
        flush_nops()
        need = lambda n: o + n <= len(buf)
        if op == 0x08 and need(6):
            reg, val = buf[o + 1], struct.unpack('>I', buf[o + 2:o + 6])[0]
            cp.load(reg, val); out.append(f'{indent}{o:06X}  CP   reg 0x{reg:02X} = 0x{val:08X}'); o += 6
        elif op == 0x10 and need(5):
            w = struct.unpack('>I', buf[o + 1:o + 5])[0]; n = bits(w, 16, 4) + 1
            if not need(5 + 4 * n): break
            vals = struct.unpack(f'>{n}I', buf[o + 5:o + 5 + 4 * n])
            out.append(f'{indent}{o:06X}  XF   addr 0x{w & 0xFFFF:04X} x{n}: ' + ' '.join(f'{v:08X}' for v in vals)); o += 5 + 4 * n
        elif op in (0x20, 0x28, 0x30, 0x38) and need(5):
            out.append(f'{indent}{o:06X}  XF indexed load {"ABCD"[(op - 0x20) // 8]} 0x{struct.unpack(">I", buf[o + 1:o + 5])[0]:08X}'); o += 5
        elif op == 0x40 and need(9):
            addr, size = struct.unpack('>2I', buf[o + 1:o + 9])
            out.append(f'{indent}{o:06X}  CALL display list 0x{addr:08X} size 0x{size:X}'); o += 9
            body = lists.get(addr & 0x3FFFFFFF)
            if body is None: out.append(f'{indent}        (list not in the dump)')
            elif depth < 2: decode(body[:size], cp, lists, out, indent + '    ', depth + 1)
        elif op == 0x48: out.append(f'{indent}{o:06X}  INVALIDATE vertex cache'); o += 1
        elif op == 0x61 and need(5):
            w = struct.unpack('>I', buf[o + 1:o + 5])[0]
            out.append(f'{indent}{o:06X}  BP   reg 0x{w >> 24:02X} = 0x{w & 0xFFFFFF:06X}'); o += 5
        elif (op & 0xF8) in DRAW and need(3):
            fmt, count = op & 7, struct.unpack('>H', buf[o + 1:o + 3])[0]
            vs = cp.vertex_size(fmt)
            if not need(3 + vs * count): out.append(f'{indent}{o:06X}  DRAW {DRAW[op & 0xF8]} vat {fmt} x{count} (vertex {vs} B): truncated'); return o
            out.append(f'{indent}{o:06X}  DRAW {DRAW[op & 0xF8]} vat {fmt} x{count} vertices of {vs} bytes'); o += 3 + vs * count
        else:
            out.append(f'{indent}{o:06X}  STOP: unknown or truncated opcode 0x{op:02X} ({len(buf) - o} bytes left)')
            return o
    flush_nops()
    return o

def main(argv):
    if len(argv) < 2: print(__doc__); return 1
    d = Dump(open(argv[1], 'rb').read())
    want_decode, want_lists = '--decode' in argv, '--lists' in argv
    cp = CPState()
    for t, frame, addr, body in d.records:
        kind = 'stream' if t == 1 else 'list  ' if t == 2 else f'type {t}'
        print(f'frame {frame:5d}  {kind}  addr 0x{addr:08X}  {len(body)} bytes')
        if t == 2 and want_lists:
            out = []
            decode(body, CPState(), d.lists, out, '    ')
            for line in out: print(line)
    if want_decode:
        stream = b''.join(body for t, _, _, body in d.records if t == 1)
        out = []
        n = decode(stream, cp, d.lists, out, '    ')
        print(f'GP stream: {len(stream)} bytes, {n} decoded' + ('' if n == len(stream) else ' (stopped)'))
        for line in out: print(line)
        return 0 if n == len(stream) else 2
    return 0

if __name__ == '__main__':
    sys.exit(main(sys.argv))
