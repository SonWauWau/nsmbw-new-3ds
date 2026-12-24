#!/usr/bin/env python3
"""gx_render.py - offline GX reference renderer: replays a --gx-dump GP stream and draws one displayed frame to PNG.

  python3 gx_render.py build/gx_dump.bin build/ram.bin out.png [--copy K] [--efb-all DIR]

  gx_dump.bin  written by wii_launcher --gx-dump (whole run: the GX state is carried from the first byte)
  ram.bin      written by wii_launcher --dump-ram at the same stop (MEM1 + module RAM, then MEM2): textures,
               vertex arrays, display lists and XF indexed loads are read from it, i.e. as they are AT THE STOP.
               Anything the game changed in RAM after the rendered frame shows up wrong.
  --copy K     render the draws before the K-th EFB->XFB copy (0-based; negative counts from the end; default -1)
  --efb-all DIR  also write every EFB->texture copy of that frame as PNG

Purpose: SEE what the game draws (first use: what the file-select screen shows) and check the GX decoding the
citro3d layer will need. NOT a Dolphin-accurate renderer. Everything below is from memory of the GX hardware
(YAGCD / libogc / Dolphin source as I remember them), NOT verified: CP VCD/VAT layouts, XF register addresses,
viewport/projection, texgen, BP register numbers and fields (TEV, KSEL, swap tables, textures, TLUT, blend, alpha
compare, z mode, scissor, EFB copy), texture formats. Approximations: nearest texel sampling, no mipmaps, no
lighting (GX formula, light register layout and specular/spot attenuation from memory), no fog, indirect textures only static matrices / 8-bit (from memory), no culling, no
z-compare before texturing differences, TEV compare modes other than R8/RGB8 treated as R8, lines/points skipped,
EFB->texture copies kept as RGBA images (format conversion skipped) and found again by their RAM address.
"""
import struct, sys, os, zlib
import numpy as np
from gx_dump import Dump, bits

EFB_W, EFB_H = 640, 528
MEM1_MAP = 0x01E00000          # WII_MEM1_MAP_SIZE: MEM1 + module RAM
MEM2_PHYS, MEM2_SIZE = 0x10000000, 64 << 20

# ---------------------------------------------------------------- guest RAM image
class Ram:
    def __init__(self, path_or_bytes):
        self.b = path_or_bytes if isinstance(path_or_bytes, (bytes, bytearray)) else open(path_or_bytes, 'rb').read()
        if len(self.b) != MEM1_MAP + MEM2_SIZE: raise ValueError(f'RAM image: {len(self.b)} bytes, expected MEM1 map + MEM2')
    def off(self, addr, n):
        p = addr & 0x3FFFFFFF
        if p + n <= MEM1_MAP: return p
        if MEM2_PHYS <= p and p + n <= MEM2_PHYS + MEM2_SIZE: return MEM1_MAP + p - MEM2_PHYS
        raise ValueError(f'guest address 0x{addr:08X}+{n} not in the RAM image')
    def read(self, addr, n): o = self.off(addr, n); return self.b[o:o + n]

def f32(u): return struct.unpack('>f', struct.pack('>I', u & 0xFFFFFFFF))[0]

# ---------------------------------------------------------------- PNG
def write_png(path, rgba):
    h, w, _ = rgba.shape
    raw = b''.join(b'\x00' + rgba[y].tobytes() for y in range(h))
    def chunk(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xFFFFFFFF)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0))
                           + chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))

# ---------------------------------------------------------------- textures (decoded to float RGBA HxWx4, 0..1)
def _c565(v):
    r = ((v >> 11) & 31) * 255 // 31; g = ((v >> 5) & 63) * 255 // 63; b = (v & 31) * 255 // 31
    return r, g, b
def _rgb5a3(v):
    if v & 0x8000:
        return ((v >> 10) & 31) * 255 // 31, ((v >> 5) & 31) * 255 // 31, (v & 31) * 255 // 31, 255
    return ((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17, ((v >> 12) & 7) * 255 // 7

def pal_entry(v, fmt):
    if fmt == 0: return (v & 0xFF, v & 0xFF, v & 0xFF, v >> 8)       # IA8: A high byte, I low byte
    if fmt == 1: return _c565(v) + (255,)
    return _rgb5a3(v)

BLOCK = {0: (8, 8, 4), 1: (8, 4, 8), 2: (8, 4, 8), 3: (4, 4, 16), 4: (4, 4, 16), 5: (4, 4, 16), 6: (4, 4, 32),
         8: (8, 8, 4), 9: (8, 4, 8), 10: (4, 4, 16), 14: (8, 8, 4)}    # block w, h, bits per texel

def tex_bytes(fmt, w, h):
    bw, bh, bpp = BLOCK[fmt]
    return ((w + bw - 1) // bw) * ((h + bh - 1) // bh) * bw * bh * bpp // 8

def decode_texture(data, fmt, w, h, pal):
    bw, bh, bpp = BLOCK[fmt]
    nbx, nby = (w + bw - 1) // bw, (h + bh - 1) // bh
    W, H = nbx * bw, nby * bh
    out = np.zeros((H, W, 4), np.uint8)
    a = np.frombuffer(data, np.uint8)
    if fmt in (0, 8):                                   # 4-bit: I4 / C4
        t = a.reshape(nby, nbx, bh, bw // 2)
        v = np.stack([t >> 4, t & 15], -1).reshape(nby, nbx, bh, bw).transpose(0, 2, 1, 3).reshape(H, W)
        if fmt == 0:
            i = (v * 17).astype(np.uint8); out[..., 0] = out[..., 1] = out[..., 2] = out[..., 3] = i
        else: out[:] = pal[v]
    elif fmt in (1, 9, 2):                              # 8-bit: I8 / C8 / IA4
        v = a.reshape(nby, nbx, bh, bw).transpose(0, 2, 1, 3).reshape(H, W)
        if fmt == 1: out[..., 0] = out[..., 1] = out[..., 2] = out[..., 3] = v
        elif fmt == 9: out[:] = pal[v]
        else:
            i = (v & 15) * 17; out[..., 0] = out[..., 1] = out[..., 2] = i; out[..., 3] = (v >> 4) * 17
    elif fmt in (3, 4, 5, 10):                          # 16-bit: IA8 / RGB565 / RGB5A3 / C14X2
        v = a.view('>u2').reshape(nby, nbx, bh, bw).transpose(0, 2, 1, 3).reshape(H, W).astype(np.int64)
        if fmt == 3:
            out[..., 0] = out[..., 1] = out[..., 2] = v & 0xFF; out[..., 3] = v >> 8
        elif fmt == 4:
            out[..., 0] = ((v >> 11) & 31) * 255 // 31; out[..., 1] = ((v >> 5) & 63) * 255 // 63
            out[..., 2] = (v & 31) * 255 // 31; out[..., 3] = 255
        elif fmt == 5:
            hi = (v & 0x8000) != 0
            out[..., 0] = np.where(hi, ((v >> 10) & 31) * 255 // 31, ((v >> 8) & 15) * 17)
            out[..., 1] = np.where(hi, ((v >> 5) & 31) * 255 // 31, ((v >> 4) & 15) * 17)
            out[..., 2] = np.where(hi, (v & 31) * 255 // 31, (v & 15) * 17)
            out[..., 3] = np.where(hi, 255, ((v >> 12) & 7) * 255 // 7)
        else: out[:] = pal[v & 0x3FFF]
    elif fmt == 6:                                      # RGBA8: 64-byte blocks, AR pairs then GB pairs
        t = a.reshape(nby, nbx, 2, 16, 2)
        A, R, G, B = t[:, :, 0, :, 0], t[:, :, 0, :, 1], t[:, :, 1, :, 0], t[:, :, 1, :, 1]
        for k, c in enumerate((R, G, B, A)):
            out[..., k] = c.reshape(nby, nbx, 4, 4).transpose(0, 2, 1, 3).reshape(H, W)
    elif fmt == 14:                                     # CMPR: 8x8 blocks of four DXT1 4x4 sub-blocks
        t = a.reshape(nby, nbx, 2, 2, 8)
        c0 = t[..., 0].astype(np.int64) << 8 | t[..., 1]; c1 = t[..., 2].astype(np.int64) << 8 | t[..., 3]
        def rgb(c): return np.stack([((c >> 11) & 31) * 255 // 31, ((c >> 5) & 63) * 255 // 63, (c & 31) * 255 // 31], -1)
        p0, p1 = rgb(c0), rgb(c1)
        gt = (c0 > c1)[..., None]
        p2 = np.where(gt, (2 * p0 + p1) // 3, (p0 + p1) // 2); p3 = np.where(gt, (p0 + 2 * p1) // 3, 0)
        palc = np.stack([p0, p1, p2, p3], -2)                          # ..., 4, 3
        pala = np.stack([np.full(c0.shape, 255), np.full(c0.shape, 255), np.full(c0.shape, 255),
                         np.where(c0 > c1, 255, 0)], -1)               # ..., 4
        idx = t[..., 4:8]                                               # 4 rows of 4 x 2 bits
        ix = np.stack([(idx >> s) & 3 for s in (6, 4, 2, 0)], -1)       # ..., row, col
        sel = ix.reshape(*ix.shape[:-2], 16)
        rgbv = np.take_along_axis(palc, sel[..., None].repeat(3, -1), -2).reshape(*ix.shape, 3)
        alv = np.take_along_axis(pala, sel, -1).reshape(ix.shape)
        img = np.concatenate([rgbv, alv[..., None]], -1)                # nby nbx sy sx 4 4 4
        out[:] = img.transpose(0, 2, 4, 1, 3, 5, 6).reshape(H, W, 4)
    else:
        raise ValueError(f'texture format {fmt} not supported')
    return (out[:h, :w].astype(np.float32) / 255.0)

# ---------------------------------------------------------------- the GP
COMP_SIZE = {0: 1, 1: 1, 2: 2, 3: 2, 4: 4}
COMP_DT = {0: '>u1', 1: '>i1', 2: '>u2', 3: '>i2', 4: '>f4'}
COLOR_SIZE = {0: 2, 1: 3, 2: 4, 3: 2, 4: 3, 5: 4}

def color_bytes(fmt, b):
    if fmt == 0: v = b[0] << 8 | b[1]; return _c565(v) + (255,)
    if fmt == 1: return (b[0], b[1], b[2], 255)
    if fmt == 2: return (b[0], b[1], b[2], 255)
    if fmt == 3: v = b[0] << 8 | b[1]; return (((v >> 12) & 15) * 17, ((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17)
    if fmt == 4:
        v = b[0] << 16 | b[1] << 8 | b[2]
        return tuple(((v >> s) & 63) * 255 // 63 for s in (18, 12, 6, 0))
    return (b[0], b[1], b[2], b[3])

class GP:
    def __init__(self, ram, lists):
        self.ram, self.lists = ram, lists
        self.cp = {}; self.xf = [0] * 0x1100; self.bp = [0] * 256
        self.bpmask = 0xFFFFFF
        self.kregs = [0] * 8
        self.tlut = {}                       # tmem offset field -> raw bytes
        self.efb = np.zeros((EFB_H, EFB_W, 4), np.float32); self.efb[..., 3] = 1
        self.z = np.full((EFB_H, EFB_W), 16777215.0, np.float32)
        self.drawing = False                 # rasterize only in the target frame
        self.xfb_copies = 0; self.targets = set(); self.frames = {}
        self.efb_tex = {}                    # EFB->texture copies: phys addr -> RGBA float image
        self.tex_cache = {}
        self.stats = {'draws': 0, 'tris': 0, 'unsupported': {}}
        self.efb_dir = None; self.efb_copies = 0
        self.done = False

    # -------- registers
    def cpreg(self, r): return self.cp.get(r, 0)
    def xf_write(self, addr, vals):
        for i, v in enumerate(vals):
            a = addr + i
            if a < len(self.xf): self.xf[a] = v
    def xf_f(self, a): return f32(self.xf[a])
    def bp_write(self, w):
        reg, val = w >> 24, w & 0xFFFFFF
        if reg == 0xFE: self.bpmask = val; return
        if 0xE0 <= reg <= 0xE7 and (val >> 23) & 1:    # TEV_KCOLOR: same addresses as TEV_COLOR, bit 23 = konst
            self.kregs[reg - 0xE0] = val; self.bpmask = 0xFFFFFF; return
        val = (self.bp[reg] & ~self.bpmask & 0xFFFFFF) | (val & self.bpmask); self.bpmask = 0xFFFFFF
        self.bp[reg] = val
        if reg == 0x65: self.load_tlut(val)
        elif reg == 0x52: self.efb_copy(val)

    def load_tlut(self, v):
        addr = (self.bp[0x64] & 0xFFFFFF) << 5
        tmem, count = v & 0x3FF, (v >> 10) & 0x7FF
        try: self.tlut[tmem] = self.ram.read(addr, count * 32)
        except ValueError: self.unsupported('TLUT load outside RAM')

    def konst(self):
        rows = []
        for i in range(4):
            ra, bg = self.kregs[2 * i], self.kregs[2 * i + 1]
            rows.append([ra & 0xFF, (bg >> 12) & 0xFF, bg & 0xFF, (ra >> 12) & 0xFF])
        return np.array(rows, np.float64) / 255.0

    def unsupported(self, what): self.stats['unsupported'][what] = self.stats['unsupported'].get(what, 0) + 1

    def efb_copy(self, v):
        tl, wh = self.bp[0x49], self.bp[0x4A]
        x0, y0 = tl & 0x3FF, (tl >> 10) & 0x3FF
        w, h = (wh & 0x3FF) + 1, ((wh >> 10) & 0x3FF) + 1
        to_xfb, clear = (v >> 14) & 1, (v >> 11) & 1
        if to_xfb:
            if self.drawing:
                img = np.clip(self.efb[y0:y0 + h, x0:x0 + w], 0, 1)
                png = (img * 255 + 0.5).astype(np.uint8); png[..., 3] = 255
                self.frames[self.xfb_copies] = (png, dict(self.stats, unsupported=dict(self.stats['unsupported'])))
                self.stats = {'draws': 0, 'tris': 0, 'unsupported': {}}
                if len(self.frames) == len(self.targets): self.done = True
            self.xfb_copies += 1
            self.drawing = self.xfb_copies in self.targets
        else:
            dst = (self.bp[0x4B] & 0xFFFFFF) << 5
            img = self.efb[y0:y0 + h, x0:x0 + w].copy()
            if (v >> 9) & 1: img = img[::2, ::2]                          # half-scale (box filter skipped)
            self.efb_tex[dst & 0x3FFFFFFF] = np.clip(img, 0, 1)
            if self.drawing and self.efb_dir:
                write_png(os.path.join(self.efb_dir, f'efbcopy_{self.efb_copies:03d}_{dst:08X}.png'),
                          (np.clip(img, 0, 1) * 255).astype(np.uint8))
            self.efb_copies += self.drawing
        if clear and self.drawing:
            ar, gb = self.bp[0x4F], self.bp[0x50]
            c = np.array([(ar & 0xFF), (gb >> 8) & 0xFF, gb & 0xFF, (ar >> 8) & 0xFF], np.float32) / 255
            pe = self.bp[0x41]
            if (pe >> 3) & 1: self.efb[y0:y0 + h, x0:x0 + w, :3] = c[:3]
            if (pe >> 4) & 1: self.efb[y0:y0 + h, x0:x0 + w, 3] = c[3]
            if self.bp[0x40] & 0x10: self.z[y0:y0 + h, x0:x0 + w] = self.bp[0x51] & 0xFFFFFF

    # -------- command stream
    def run(self, buf, depth=0):
        o, n = 0, len(buf)
        while o < n and not self.done:
            op = buf[o]
            if op == 0x00 or op == 0x48: o += 1; continue
            if op == 0x08:
                if o + 6 > n: return o
                self.cp[buf[o + 1]] = struct.unpack_from('>I', buf, o + 2)[0]; o += 6
            elif op == 0x10:
                w = struct.unpack_from('>I', buf, o + 1)[0]; cnt = ((w >> 16) & 15) + 1
                if o + 5 + 4 * cnt > n: return o
                self.xf_write(w & 0xFFFF, struct.unpack_from(f'>{cnt}I', buf, o + 5)); o += 5 + 4 * cnt
            elif op in (0x20, 0x28, 0x30, 0x38):
                if o + 5 > n: return o
                w = struct.unpack_from('>I', buf, o + 1)[0]
                arr = 12 + (op - 0x20) // 8
                idx, cnt, addr = w >> 16, ((w >> 12) & 15) + 1, w & 0xFFF
                base, stride = self.cpreg(0xA0 + arr), self.cpreg(0xB0 + arr)
                try: self.xf_write(addr, struct.unpack('>%dI' % cnt, self.ram.read(base + idx * stride, 4 * cnt)))
                except ValueError: self.unsupported('XF indexed load outside RAM')
                o += 5
            elif op == 0x40:
                if o + 9 > n: return o
                addr, size = struct.unpack_from('>2I', buf, o + 1); o += 9
                try: body = self.ram.read(addr, size)
                except ValueError: body = self.lists.get(addr & 0x3FFFFFFF, b'')[:size]
                if depth < 4: self.run(body, depth + 1)
            elif op == 0x61:
                if o + 5 > n: return o
                self.bp_write(struct.unpack_from('>I', buf, o + 1)[0]); o += 5
            elif op & 0x80:
                if o + 3 > n: return o
                fmt, count = op & 7, struct.unpack_from('>H', buf, o + 1)[0]
                rd = self.vertex_reader(fmt)
                need = rd[0] * count
                if o + 3 + need > n: return o
                if self.drawing: self.draw(op & 0xF8, rd, buf, o + 3, count)
                o += 3 + need
            elif depth > 0:                    # a called display list overwritten in RAM after its call (RAM is AT THE STOP)
                self.unsupported('display list no longer parses (changed after its call): rest skipped')
                return n
            else:
                raise ValueError(f'unknown GP opcode 0x{op:02X} at offset {o} (depth {depth})')
        return o

    # -------- vertices
    def vertex_reader(self, fmt):
        lo, hi = self.cpreg(0x50), self.cpreg(0x60)
        a, b, c = self.cpreg(0x70 + fmt), self.cpreg(0x80 + fmt), self.cpreg(0x90 + fmt)
        key = (lo, hi, a, b, c)
        if key in self.__dict__.setdefault('_rcache', {}): return self._rcache[key]
        items = []   # (kind, attr index, desc, size, extra)
        size = 0
        if lo & 1: items.append(('pnmtx', 0, 1, 1, None)); size += 1
        for i in range(8):
            if (lo >> (1 + i)) & 1: items.append(('texmtx', i, 1, 1, None)); size += 1
        def add(kind, attr, desc, direct, extra):
            nonlocal size
            if desc == 0: return
            s = direct if desc == 1 else desc - 1
            items.append((kind, attr, desc, s, extra)); size += s
        pcnt, pfmt, pshift = bits(a, 0, 1), bits(a, 1, 3), bits(a, 4, 5)
        add('pos', 0, bits(lo, 9, 2), (3 if pcnt else 2) * COMP_SIZE.get(pfmt, 0), (3 if pcnt else 2, pfmt, pshift))
        nd = bits(lo, 11, 2)
        if nd:                                          # normal (+ binormal/tangent, skipped): read for texgen row 1
            nn = 9 if bits(a, 9, 1) else 3
            s = nn * COMP_SIZE.get(bits(a, 10, 3), 0) if nd == 1 else (nd - 1) * (3 if (nn == 9 and bits(a, 31, 1)) else 1)
            items.append(('nrm', 1, nd, s, bits(a, 10, 3))); size += s
        add('col', 0, bits(lo, 13, 2), COLOR_SIZE.get(bits(a, 14, 3), 0), bits(a, 14, 3))
        add('col', 1, bits(lo, 15, 2), COLOR_SIZE.get(bits(a, 18, 3), 0), bits(a, 18, 3))
        tex = [(bits(a, 21, 1), bits(a, 22, 3), bits(a, 25, 5)), (bits(b, 0, 1), bits(b, 1, 3), bits(b, 4, 5)),
               (bits(b, 9, 1), bits(b, 10, 3), bits(b, 13, 5)), (bits(b, 18, 1), bits(b, 19, 3), bits(b, 22, 5)),
               (bits(b, 27, 1), bits(b, 28, 3), bits(c, 0, 5)), (bits(c, 5, 1), bits(c, 6, 3), bits(c, 9, 5)),
               (bits(c, 14, 1), bits(c, 15, 3), bits(c, 18, 5)), (bits(c, 23, 1), bits(c, 24, 3), bits(c, 27, 5))]
        for i, (cnt, f, sh) in enumerate(tex):
            add('tex', i, bits(hi, 2 * i, 2), (2 if cnt else 1) * COMP_SIZE.get(f, 0), (2 if cnt else 1, f, sh))
        r = (size, items)
        self._rcache[key] = r
        return r

    def read_vertices(self, rd, buf, o, count):
        size, items = rd
        verts = []
        xf = self.xf
        mi_a, mi_b = xf[0x1018], xf[0x1019]
        for k in range(count):
            p = o + k * size
            v = {'pn': mi_a & 63, 'tm': [(mi_a >> 6) & 63, (mi_a >> 12) & 63, (mi_a >> 18) & 63, (mi_a >> 24) & 63,
                                          mi_b & 63, (mi_b >> 6) & 63, (mi_b >> 12) & 63, (mi_b >> 18) & 63],
                 'pos': (0.0, 0.0, 0.0), 'nrm': (0.0, 0.0, 1.0), 'col': [None, None], 'tex': [None] * 8}
            for kind, attr, desc, s, extra in items:
                raw = buf[p:p + s]; p += s
                if kind == 'pnmtx': v['pn'] = raw[0]; continue
                if kind == 'texmtx': v['tm'][attr] = raw[0]; continue
                if kind == 'nrm':                       # fixed point: 6 fraction bits for bytes, 14 for shorts (from memory)
                    if desc != 1:
                        idx = raw[0] if desc == 2 else raw[0] << 8 | raw[1]
                        n = 3 * COMP_SIZE.get(extra, 4)
                        try: raw = self.ram.read(self.cpreg(0xA1) + idx * self.cpreg(0xB1), n)
                        except ValueError: self.unsupported('normal array outside RAM'); continue
                    vals = np.frombuffer(raw[:3 * COMP_SIZE.get(extra, 4)], COMP_DT.get(extra, '>f4'), 3).astype(np.float64)
                    if extra in (0, 1): vals = vals / 64.0
                    elif extra in (2, 3): vals = vals / 16384.0
                    v['nrm'] = (vals[0], vals[1], vals[2])
                    continue
                arr = {'pos': 0, 'col': 2 + attr, 'tex': 4 + attr}[kind]
                if desc != 1:
                    idx = raw[0] if desc == 2 else raw[0] << 8 | raw[1]
                    if kind == 'col': n = COLOR_SIZE.get(extra, 4)
                    else: n = extra[0] * COMP_SIZE.get(extra[1], 4)
                    try: raw = self.ram.read(self.cpreg(0xA0 + arr) + idx * self.cpreg(0xB0 + arr), n)
                    except ValueError: self.unsupported('vertex array outside RAM'); raw = bytes(n)
                if kind == 'col':
                    v['col'][attr] = color_bytes(extra, raw)
                else:
                    cnt, f, sh = extra
                    vals = np.frombuffer(raw, COMP_DT.get(f, '>f4'), cnt).astype(np.float64)
                    if f != 4: vals = vals / (1 << sh)
                    if kind == 'pos': v['pos'] = (vals[0], vals[1], vals[2] if cnt == 3 else 0.0)
                    else: v['tex'][attr] = (vals[0], vals[1] if cnt == 2 else 0.0)
            verts.append(v)
        return verts

    def mtx(self, row, nrows=3, base=0):
        a = base + row * 4
        return np.array([[self.xf_f(a + r * 4 + c) for c in range(4)] for r in range(nrows)])

    def lights(self, mask, reg, pv, n):
        """Sum over enabled lights of color * diffuse * attenuation (RGBA, 0..1). FROM MEMORY (Dolphin's lighting
        shader generator): light i at XF 0x600 + 16 i: +3 color RGBA, +4..6 cos atten A0-A2, +7..9 dist atten K0-K2,
        +A..C position, +D..F direction (view space). Channel bits: 7-8 diffuse fn (0 none, 1 sign, 2 clamp),
        9 attenuation on, 10 attn fn (1 spot, 0 specular)."""
        dfn, attn_on, spot = (reg >> 7) & 3, (reg >> 9) & 1, (reg >> 10) & 1
        out = np.zeros(4)
        for i in range(8):
            if not (mask >> i) & 1: continue
            b = 0x600 + 16 * i
            col = np.array([(self.xf[b + 3] >> s_) & 0xFF for s_ in (24, 16, 8, 0)], np.float64) / 255.0
            A = [self.xf_f(b + 4 + k) for k in range(3)]; K = [self.xf_f(b + 7 + k) for k in range(3)]
            lpos = np.array([self.xf_f(b + 10 + k) for k in range(3)]); ldir_ = np.array([self.xf_f(b + 13 + k) for k in range(3)])
            if attn_on and not spot:                       # specular: direction from the light position, half-angle
                ldir = lpos / max(1e-9, np.linalg.norm(lpos))
                d = max(0.0, float(np.dot(n, ldir_))) if np.dot(n, ldir) >= 0 else 0.0
                attn = max(0.0, A[0] + A[1] * d + A[2] * d * d) / max(1e-9, K[0] + K[1] * d + K[2] * d * d)
            else:
                lv = lpos - pv[:3]; dist = max(1e-9, float(np.linalg.norm(lv))); ldir = lv / dist
                if attn_on:                                # spot
                    c = max(0.0, float(np.dot(ldir, ldir_)))
                    attn = max(0.0, A[0] + A[1] * c + A[2] * c * c) / max(1e-9, K[0] + K[1] * dist + K[2] * dist * dist)
                else: attn = 1.0
            dot = float(np.dot(n, ldir))
            diff = 1.0 if dfn == 0 else dot if dfn == 1 else max(0.0, dot)
            out += col * diff * attn
        return out

    def transform(self, verts):
        """-> screen x, y, z, w (1/w for interpolation), colors (2x RGBA), texcoords (8 x (s,t))"""
        xf = self.xf
        proj = [self.xf_f(0x1020 + i) for i in range(6)]; ortho = xf[0x1026] & 1
        sx, sy, sz, ox, oy, oz = (self.xf_f(0x101A + i) for i in range(6))
        out = []
        ncol = xf[0x1009] & 3
        chans = [xf[0x100E], xf[0x100F], xf[0x1010], xf[0x1011]]
        mats = [xf[0x100C], xf[0x100D]]; ambs = [xf[0x100A], xf[0x100B]]
        ntex = xf[0x103F] & 15
        dual = xf[0x1012] & 1
        mcache = {}
        def m(row, n, base=0, stride=4):
            k = (row, n, base, stride)
            if k not in mcache:
                mcache[k] = self.mtx(row, n, base) if stride == 4 else np.array(
                    [[self.xf_f(base + row * 3 + r * 3 + c) for c in range(3)] for r in range(n)])   # normal mtx: 3x3, rows of 3
            return mcache[k]
        for v in verts:
            x, y, z = v['pos']
            pv = m(v['pn'], 3) @ np.array([x, y, z, 1.0])
            if ortho: cx, cy, cz, cw = proj[0] * pv[0] + proj[1], proj[2] * pv[1] + proj[3], proj[4] * pv[2] + proj[5], 1.0
            else: cx, cy, cz, cw = proj[0] * pv[0] + proj[1] * pv[2], proj[2] * pv[1] + proj[3] * pv[2], proj[4] * pv[2] + proj[5], -pv[2]
            if cw <= 1e-6: out.append(None); continue
            X = cx / cw * sx + ox - 342; Y = cy / cw * sy + oy - 342; Z = cz / cw * sz + oz
            cols = []
            nview = None
            for ch in range(2):
                rgba = []
                for part, reg in ((0, chans[ch]), (1, chans[2 + ch])):
                    if ch >= ncol: rgba.append((0, 0, 0, 0)); continue
                    vc = v['col'][ch]
                    def regc(r): return tuple((r >> s_) & 0xFF for s_ in (24, 16, 8, 0))
                    mat = vc if (reg & 1 and vc is not None) else regc(mats[ch])
                    if reg & 2:                    # lighting: mat * clamp(amb + sum(light * diffuse * atten))
                        amb = vc if (reg >> 6 & 1 and vc is not None) else regc(ambs[ch])
                        acc = np.array(amb, np.float64) / 255.0
                        mask = ((reg >> 2) & 15) | (((reg >> 11) & 15) << 4)
                        if mask:
                            if nview is None:
                                nview = m(v['pn'] & 31, 3, 0x400, 3) @ np.array(v['nrm'])
                                nview = nview / max(1e-9, np.linalg.norm(nview))
                            acc = acc + self.lights(mask, reg, pv, nview)
                        acc = np.clip(acc, 0.0, 1.0)
                        mat = tuple(int(mv * a_ + 0.5) for mv, a_ in zip(mat, acc))
                    rgba.append(mat)
                cols.append((rgba[0][0], rgba[0][1], rgba[0][2], rgba[1][3]))
            texs = []
            for i in range(ntex):
                info = xf[0x1040 + i]
                stq, inform, typ, row = (info >> 1) & 1, (info >> 2) & 1, (info >> 4) & 7, (info >> 7) & 31
                if typ != 0:
                    if typ in (2, 3):            # color texgen: s,t from color0
                        c0 = cols[0]; texs.append((c0[0] / 255, c0[1] / 255)); continue
                    self.unsupported(f'texgen type {typ}'); texs.append((0.0, 0.0)); continue
                if row == 0: src = np.array([x, y, z, 1.0])
                elif row == 1: n_ = v['nrm']; src = np.array([n_[0], n_[1], n_[2], 1.0])   # GX_TG_NRM (model space)
                elif 5 <= row <= 12:
                    t = v['tex'][row - 5] or (0.0, 0.0); src = np.array([t[0], t[1], 1.0, 1.0])
                else: self.unsupported(f'texgen source row {row}'); src = np.array([0.0, 0.0, 1.0, 1.0])
                if not inform: src[2] = 1.0
                tm = v['tm'][i]
                r = m(tm, 3 if stq else 2) @ src
                if not stq: r = np.array([r[0], r[1], 1.0])
                if dual:
                    pinfo = xf[0x1050 + i]
                    if (pinfo >> 8) & 1: r = r / max(1e-9, np.linalg.norm(r))
                    r = m(pinfo & 63, 3, 0x500) @ np.array([r[0], r[1], r[2], 1.0])
                q = r[2] if abs(r[2]) > 1e-9 else 1e-9
                texs.append((r[0] / q, r[1] / q))
            out.append((X, Y, Z, 1.0 / cw, cols, texs))
        return out

    # -------- rasterizer
    def draw(self, prim, rd, buf, o, count):
        self.stats['draws'] += 1
        vs = self.transform(self.read_vertices(rd, buf, o, count))
        tris = []
        if prim in (0x80, 0x88):
            for i in range(0, count - 3, 4): tris += [(i, i + 1, i + 2), (i, i + 2, i + 3)]
        elif prim == 0x90: tris = [(i, i + 1, i + 2) for i in range(0, count - 2, 3)]
        elif prim == 0x98: tris = [(i, i + 1, i + 2) for i in range(count - 2)]
        elif prim == 0xA0: tris = [(0, i, i + 1) for i in range(1, count - 1)]
        else: self.unsupported(f'primitive 0x{prim:02X}'); return
        st = self.pixel_state()
        for t in tris:
            if any(vs[i] is None for i in t): self.unsupported('vertex behind the camera'); continue
            self.raster(st, [vs[i] for i in t])

    def pixel_state(self):
        bp = self.bp
        gen = bp[0x00]
        nstages = ((gen >> 10) & 15) + 1
        st = {'nstages': nstages, 'stages': []}
        regs = []
        konst = []
        for i in range(4):
            ra, bg = bp[0xE0 + 2 * i], bp[0xE1 + 2 * i]
            def s11(x): x &= 0x7FF; return x - 0x800 if x & 0x400 else x
            regs.append([s11(ra), s11(bg >> 12), s11(bg), s11(ra >> 12)])
        st['regs'] = np.array(regs, np.float32) / 255.0
        st['konst'] = self.konst()
        swaps = []
        for t in range(4):
            a, b = bp[0xF6 + 2 * t], bp[0xF7 + 2 * t]
            swaps.append([a & 3, (a >> 2) & 3, b & 3, (b >> 2) & 3])
        for s in range(nstages):
            order = bp[0x28 + s // 2] >> (12 * (s & 1))
            ksel = bp[0xF6 + s // 2] >> (10 * (s & 1))
            st['stages'].append({
                'texmap': order & 7, 'texcoord': (order >> 3) & 7, 'texen': (order >> 6) & 1, 'chan': (order >> 7) & 7,
                'cenv': bp[0xC0 + 2 * s], 'aenv': bp[0xC1 + 2 * s], 'kc': (ksel >> 4) & 31, 'ka': (ksel >> 9) & 31,
                'rswap': swaps[bp[0xC1 + 2 * s] & 3], 'tswap': swaps[(bp[0xC1 + 2 * s] >> 2) & 3]})
        st['nind'] = (gen >> 16) & 7; st['iref'] = bp[0x27]; st['ss'] = (bp[0x25], bp[0x26])
        st['indcmd'] = [bp[0x10 + i] for i in range(nstages)]; st['indmtx'] = [bp[0x06 + i] for i in range(9)]
        st['blend'] = bp[0x41]; st['zmode'] = bp[0x40]; st['acmp'] = bp[0xF3]
        sc0, sc1 = bp[0x20], bp[0x21]
        st['scissor'] = ((sc0 >> 12) & 0x7FF) - 342, (sc0 & 0x7FF) - 342, ((sc1 >> 12) & 0x7FF) - 342, (sc1 & 0x7FF) - 342
        return st

    def texture(self, mapi):
        bp = self.bp
        if mapi < 4: m0, im0, im3, tl = bp[0x80 + mapi], bp[0x88 + mapi], bp[0x94 + mapi], bp[0x98 + mapi]
        else: j = mapi - 4; m0, im0, im3, tl = bp[0xA0 + j], bp[0xA8 + j], bp[0xB4 + j], bp[0xB8 + j]
        w, h, fmt = (im0 & 0x3FF) + 1, ((im0 >> 10) & 0x3FF) + 1, (im0 >> 20) & 15
        addr = (im3 & 0xFFFFFF) << 5
        key = (addr, w, h, fmt, tl)
        hit = self.efb_tex.get(addr & 0x3FFFFFFF)
        if hit is not None: return hit, m0
        if key not in self.tex_cache:
            pal = None
            if fmt in (8, 9, 10):
                raw = self.tlut.get(tl & 0x3FF, b'')
                n = len(raw) // 2
                pal = np.zeros((16384 if fmt == 10 else 256, 4), np.uint8)
                pf = (tl >> 10) & 3
                for i in range(min(n, len(pal))): pal[i] = pal_entry(raw[2 * i] << 8 | raw[2 * i + 1], pf)
            try:
                img = decode_texture(self.ram.read(addr, tex_bytes(fmt, w, h)), fmt, w, h, pal)
            except ValueError as e:
                self.unsupported(f'texture: {e}'); img = np.ones((h, w, 4), np.float32)
            if len(self.tex_cache) > 256: self.tex_cache.clear()
            self.tex_cache[key] = img
        return self.tex_cache[key], m0

    def raster(self, st, v):
        (x0, y0, z0, q0, c0, t0), (x1, y1, z1, q1, c1, t1), (x2, y2, z2, q2, c2, t2) = v
        sl, stp, sr, sb = st['scissor']
        minx = max(int(np.floor(min(x0, x1, x2))), 0, sl); maxx = min(int(np.ceil(max(x0, x1, x2))), EFB_W - 1, sr)
        miny = max(int(np.floor(min(y0, y1, y2))), 0, stp); maxy = min(int(np.ceil(max(y0, y1, y2))), EFB_H - 1, sb)
        if minx > maxx or miny > maxy: return
        area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0)
        if abs(area) < 1e-9: return
        ys, xs = np.mgrid[miny:maxy + 1, minx:maxx + 1]
        px, py = xs + 0.5, ys + 0.5
        w0 = ((x1 - px) * (y2 - py) - (x2 - px) * (y1 - py)) / area
        w1 = ((x2 - px) * (y0 - py) - (x0 - px) * (y2 - py)) / area
        w2 = 1 - w0 - w1
        inside = (w0 >= 0) & (w1 >= 0) & (w2 >= 0)
        if not inside.any(): return
        self.stats['tris'] += 1
        yy, xx = ys[inside], xs[inside]
        b0, b1, b2 = w0[inside], w1[inside], w2[inside]
        z = b0 * z0 + b1 * z1 + b2 * z2
        pq = b0 * q0 + b1 * q1 + b2 * q2
        def pinterp(a0, a1, a2):          # perspective-correct
            return (b0 * a0 * q0 + b1 * a1 * q1 + b2 * a2 * q2) / pq
        n = len(yy)
        ras = [np.stack([pinterp(c0[ch][k], c1[ch][k], c2[ch][k]) for k in range(4)], -1) / 255.0 for ch in range(2)]
        tcs = [(pinterp(t0[i][0], t1[i][0], t2[i][0]), pinterp(t0[i][1], t1[i][1], t2[i][1])) for i in range(min(len(t0), len(t1), len(t2)))]
        regs = [st['regs'][i].reshape(1, 4).repeat(n, 0).astype(np.float64) for i in range(4)]
        kons = st['konst']
        ind = self.indirect_samples(st, tcs, n)
        prev_tr = np.zeros((n, 2))
        for si, s in enumerate(st['stages']):
            if s['texen'] and s['texcoord'] < len(tcs):
                img, mode = self.texture(s['texmap'])
                H, W = img.shape[:2]
                u, vv = tcs[s['texcoord']]
                if st['indcmd'][si]:
                    u, vv, prev_tr = self.indirect_coord(st['indcmd'][si], st['indmtx'], ind, u, vv, W, H, prev_tr)
                tx = self.wrap(np.floor(u * W).astype(np.int64), W, mode & 3)
                ty = self.wrap(np.floor(vv * H).astype(np.int64), H, (mode >> 2) & 3)
                tex = img[ty, tx].astype(np.float64)
                tex = tex[:, s['tswap']]
            else:
                tex = np.zeros((n, 4))
            chan = s['chan']
            rc = ras[chan] if chan in (0, 1) else np.zeros((n, 4))
            rc = rc[:, s['rswap']]
            kc = self.ksel(s['kc'], kons, n, True); ka = self.ksel(s['ka'], kons, n, False)
            cin = [regs[0][:, :3], regs[0][:, 3:4].repeat(3, 1), regs[1][:, :3], regs[1][:, 3:4].repeat(3, 1),
                   regs[2][:, :3], regs[2][:, 3:4].repeat(3, 1), regs[3][:, :3], regs[3][:, 3:4].repeat(3, 1),
                   tex[:, :3], tex[:, 3:4].repeat(3, 1), rc[:, :3], rc[:, 3:4].repeat(3, 1),
                   np.ones((n, 3)), np.full((n, 3), 0.5), kc, np.zeros((n, 3))]
            ain = [regs[0][:, 3], regs[1][:, 3], regs[2][:, 3], regs[3][:, 3], tex[:, 3], rc[:, 3], ka, np.zeros(n)]
            ce, ae = s['cenv'], s['aenv']
            col = self.tev(cin[(ce >> 12) & 15], cin[(ce >> 8) & 15], cin[(ce >> 4) & 15], cin[ce & 15], ce)
            alp = self.tev(ain[(ae >> 13) & 7], ain[(ae >> 10) & 7], ain[(ae >> 7) & 7], ain[(ae >> 4) & 7], ae)
            regs[(ce >> 22) & 3] = np.concatenate([col, regs[(ce >> 22) & 3][:, 3:4]], 1)
            r2 = regs[(ae >> 22) & 3].copy(); r2[:, 3] = alp; regs[(ae >> 22) & 3] = r2
        # the last stage's destination registers are the output (Dolphin PixelShaderGen: "The results of the last
        # texenv stage are put onto the screen, regardless of the used destination register")
        lc, la = (st['stages'][-1]['cenv'] >> 22) & 3, (st['stages'][-1]['aenv'] >> 22) & 3
        out = np.clip(np.concatenate([regs[lc][:, :3], regs[la][:, 3:4]], 1), 0, 1)
        # alpha compare
        ac = st['acmp']
        a = out[:, 3] * 255
        def cmp(f, ref):
            return [np.zeros(n, bool), a < ref, a == ref, a <= ref, a > ref, a != ref, a >= ref, np.ones(n, bool)][f]
        r0, r1 = cmp((ac >> 16) & 7, ac & 0xFF), cmp((ac >> 19) & 7, (ac >> 8) & 0xFF)
        lg = (ac >> 22) & 3
        keep = [r0 & r1, r0 | r1, r0 ^ r1, ~(r0 ^ r1)][lg]
        zm = st['zmode']
        if zm & 1:
            zf = (zm >> 1) & 7
            cur = self.z[yy, xx]
            zt = [np.zeros(n, bool), z < cur, z == cur, z <= cur, z > cur, z != cur, z >= cur, np.ones(n, bool)][zf]
            keep &= zt
        if not keep.any(): return
        yy, xx, out, z = yy[keep], xx[keep], out[keep], z[keep]
        if zm & 1 and zm & 0x10: self.z[yy, xx] = z
        bl = st['blend']
        dst = self.efb[yy, xx].astype(np.float64)
        if bl & 1:
            def fac(f, src_side):
                sa, da = out[:, 3:4], dst[:, 3:4]
                other = dst if src_side else out
                return [np.zeros_like(out), np.ones_like(out), other, 1 - other, sa.repeat(4, 1), 1 - sa.repeat(4, 1),
                        da.repeat(4, 1), 1 - da.repeat(4, 1)][f]
            sf, df = fac((bl >> 8) & 7, True), fac((bl >> 5) & 7, False)
            res = dst - out if (bl >> 11) & 1 else out * sf + dst * df
            if (bl >> 11) & 1: res = np.abs(res)
        else:
            res = out
        res = np.clip(res, 0, 1)
        if (bl >> 3) & 1: self.efb[yy, xx, :3] = res[:, :3]
        if (bl >> 4) & 1: self.efb[yy, xx, 3] = res[:, 3]

    def indirect_samples(self, st, tcs, n):
        """Indirect stages: sample texmap bi at texcoord bc scaled by 1/2^ss -> (n, 4) ints 0..255. FROM MEMORY
        (Dolphin): BP 0x27 IREF 6 bits per stage (bi 3, bc 3), BP 0x25/0x26 scale s/t 4 bits each, 2 stages per reg."""
        out = []
        for i in range(st['nind']):
            ref = st['iref'] >> (6 * i); bi, bc = ref & 7, (ref >> 3) & 7
            ssr = st['ss'][i // 2] >> (8 * (i & 1)); ss, ts = ssr & 15, (ssr >> 4) & 15
            if bc >= len(tcs): self.unsupported('indirect texcoord missing'); out.append(np.zeros((n, 4), np.int64)); continue
            img, mode = self.texture(bi)
            H, W = img.shape[:2]
            u, v = tcs[bc][0] / (1 << ss), tcs[bc][1] / (1 << ts)
            tx = self.wrap(np.floor(u * W).astype(np.int64), W, mode & 3)
            ty = self.wrap(np.floor(v * H).astype(np.int64), H, (mode >> 2) & 3)
            out.append(np.round(img[ty, tx].astype(np.float64) * 255).astype(np.int64))
        return out

    def indirect_coord(self, cmd, mregs, ind, u, v, W, H, prev_tr):
        """One TEV stage's indirect texcoord. FROM MEMORY (Dolphin's pixel shader generator), flagged:
        IND_CMD (BP 0x10+stage): bt 0-1, fmt 2-3 (0 = 8 bit), bias 4-6 (s,t,u: -128 for 8 bit), bs 7-8 (alpha bump),
        mid 9-12 (1-3 static matrix 0-2, 5-7 / 9-11 dynamic), sw 13-15, tw 16-18 (wrap regular coord: 0 off,
        1..5 = 256,128,64,32,16 texels, 6 = to zero), fb 20 (add previous stage's offset).
        Indirect sample (s,t,u) = (A, B, G). Matrix i: BP 0x06+3i: ma|mb<<11|s0<<22, mc|md<<11|s1<<22, me|mf<<11|s2<<22
        (s11 values); offset = ((ma,mc,me).v, (mb,md,mf).v) / 8 * 2^(s - 17) in 1/128 texel units."""
        bt, fmt, bias, bs = cmd & 3, (cmd >> 2) & 3, (cmd >> 4) & 7, (cmd >> 7) & 3
        mid, sw, tw, fb = (cmd >> 9) & 15, (cmd >> 13) & 7, (cmd >> 16) & 7, (cmd >> 20) & 1
        n = len(u)
        tr = np.zeros((n, 2))
        if bt < len(ind):
            smp = ind[bt]
            vec = np.stack([smp[:, 3], smp[:, 2], smp[:, 1]], 1).astype(np.float64)
            if fmt != 0: self.unsupported(f'indirect format {fmt}')
            for k in range(3):
                if (bias >> k) & 1: vec[:, k] -= 128 if fmt == 0 else -1
            if bs: self.unsupported('indirect alpha bump')
            if 1 <= mid <= 3:
                r = mregs[3 * (mid - 1): 3 * mid]
                def s11(x): x &= 0x7FF; return x - 0x800 if x & 0x400 else x
                ma, mb, mc, md, me, mf = s11(r[0]), s11(r[0] >> 11), s11(r[1]), s11(r[1] >> 11), s11(r[2]), s11(r[2] >> 11)
                sc = ((r[0] >> 22) & 3) | (((r[1] >> 22) & 3) << 2) | (((r[2] >> 22) & 3) << 4)
                tr = np.stack([vec @ np.array([ma, mc, me]), vec @ np.array([mb, md, mf])], 1) / 8.0 * 2.0 ** (sc - 17)
            elif mid: self.unsupported(f'indirect dynamic matrix {mid}')
        else: self.unsupported('indirect stage missing')
        if fb: tr = tr + prev_tr
        def wrapc(c, code, size):                   # regular coord in 1/128 texel units
            if code == 6: return np.zeros_like(c)
            if 1 <= code <= 5: return np.mod(c, (256 >> (code - 1)) * 128)
            return c
        cu = wrapc(u * W * 128, sw, W) + tr[:, 0]; cv = wrapc(v * H * 128, tw, H) + tr[:, 1]
        return cu / (128 * W), cv / (128 * H), tr

    @staticmethod
    def wrap(i, n, mode):
        if mode == 1: return np.mod(i, n)
        if mode == 2:
            m = np.mod(i, 2 * n); return np.where(m < n, m, 2 * n - 1 - m)
        return np.clip(i, 0, n - 1)

    @staticmethod
    def tev(a, b, c, d, env):
        bias, sub, clamp, scale = (env >> 16) & 3, (env >> 18) & 1, (env >> 19) & 1, (env >> 20) & 3
        if bias == 3:     # compare mode: R8 / RGB8 (others approximated as R8)
            mode = (scale << 1) | sub
            if a.ndim == 2 and mode in (6, 7):
                m = (a * 255).round() > (b * 255).round() if mode == 6 else (a * 255).round() == (b * 255).round()
            else:
                a0 = a[:, 0] if a.ndim == 2 else a; b0 = b[:, 0] if b.ndim == 2 else b
                m = (a0 * 255).round() > (b0 * 255).round() if mode % 2 == 0 else (a0 * 255).round() == (b0 * 255).round()
                if a.ndim == 2: m = m[:, None]
            r = d + np.where(m, c, 0)
        else:
            lerp = a * (1 - c) + b * c
            r = (d - lerp if sub else d + lerp) + [0, 0.5, -0.5, 0][bias]
            r = r * [1, 2, 4, 0.5][scale]
        return np.clip(r, 0, 1) if clamp else np.clip(r, -4, 4)

    def ksel(self, sel, kons, n, color):
        fr = {0: 1, 1: 7 / 8, 2: 3 / 4, 3: 5 / 8, 4: 1 / 2, 5: 3 / 8, 6: 1 / 4, 7: 1 / 8}
        if sel in fr: v = np.full((n, 3) if color else n, fr[sel]); return v
        if color and 12 <= sel <= 15: return kons[sel - 12, :3].reshape(1, 3).repeat(n, 0).astype(np.float64)
        if sel >= 16:
            k, comp = (sel - 16) & 3, (sel - 16) >> 2          # comp 0 R, 1 G, 2 B, 3 A
            val = kons[k, comp]
            return np.full((n, 3) if color else n, val)
        self.unsupported(f'ksel {sel}'); return np.zeros((n, 3) if color else n)

def main(argv):
    if len(argv) < 4: print(__doc__); return 1
    dump_path, ram_path, out_path = argv[1:4]
    copies, efb_dir = [-1], None
    if '--copy' in argv: copies = [int(x) for x in argv[argv.index('--copy') + 1].split(',')]
    if '--efb-all' in argv: efb_dir = argv[argv.index('--efb-all') + 1]; os.makedirs(efb_dir, exist_ok=True)
    d = Dump(open(dump_path, 'rb').read(), allow_truncated_tail=True)
    if d.truncated_tail is not None: print(f'note: last record (offset {d.truncated_tail}) was cut by the stop, dropped')
    stream = b''.join(body for t, _, _, body in d.records if t == 1)
    ram = Ram(ram_path)
    total = None
    if any(k < 0 for k in copies):           # pass 1: count EFB->XFB copies (state only)
        g = GP(ram, d.lists)
        used = g.run(stream)
        total = g.xfb_copies
        print(f'GP stream {len(stream)} bytes, {used} decoded, {total} EFB->XFB copies')
        copies = [k if k >= 0 else total + k for k in copies]
    g2 = GP(ram, d.lists)                     # pass 2: replay, rasterize the frames ending at the wanted copies
    g2.efb_dir = efb_dir
    g2.targets = set(copies)
    g2.drawing = 0 in g2.targets
    g2.run(stream)
    if total is None: print(f'GP stream {len(stream)} bytes, {g2.xfb_copies} EFB->XFB copies seen')
    base, ext = os.path.splitext(out_path)
    for k in sorted(copies):
        if k not in g2.frames: print(f'copy {k}: not reached'); continue
        png, stats = g2.frames[k]
        path = out_path if len(copies) == 1 else f'{base}_{k:05d}{ext}'
        write_png(path, png)
        print(f'wrote {path}: copy {k} ({png.shape[1]}x{png.shape[0]}), {stats["draws"]} draws, {stats["tris"]} triangles rasterized')
        for what, nn in sorted(stats['unsupported'].items()): print(f'  not handled: {what} x{nn}')
    return 0

if __name__ == '__main__':
    sys.exit(main(sys.argv))
