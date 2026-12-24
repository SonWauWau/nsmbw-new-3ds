#!/usr/bin/env python3
"""Tests gx_render.py on synthetic GP streams. Compares against what gx_render.py's own GX model (from memory,
see its docstring) should produce, NOT against Dolphin or hardware: it catches decoder/rasterizer regressions
and checks the pieces fit (vertex reading, ortho transform + viewport, TEV, textures, blending, EFB copy)."""
import struct, sys, numpy as np
from gx_render import GP, Ram, MEM1_MAP, MEM2_SIZE, decode_texture, tex_bytes
OK = BAD = 0
def check(c, m):
    global OK, BAD
    if c: OK += 1
    else: BAD += 1; print('FAIL', m)

def bp(reg, val): return struct.pack('>BI', 0x61, (reg << 24) | (val & 0xFFFFFF))
def cp(reg, val): return struct.pack('>BBI', 0x08, reg, val)
def xf(addr, *vals): return struct.pack('>BI', 0x10, ((len(vals) - 1) << 16) | addr) + b''.join(struct.pack('>I', v) for v in vals)
def fu(f): return struct.unpack('>I', struct.pack('>f', f))[0]

def setup(ntev=1, tex=False):
    s = b''
    s += xf(0x0000, *[fu(v) for v in (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0)])          # PNMTX0 = identity
    s += xf(0x1018, 0)                                                                 # MATINDEX: pos 0, tex 0
    s += xf(0x1020, *[fu(v) for v in (2 / 640, -1, -2 / 456, 1, -1, 0)], 1)            # ortho: x,y in pixels
    s += xf(0x101A, *[fu(v) for v in (320, -228, 16777215, 342 + 320, 342 + 228, 0)])  # viewport 640x456
    s += xf(0x1009, 1) + xf(0x100E, 1) + xf(0x1010, 1)                                 # 1 channel, colors from vertex
    s += bp(0x20, (342 << 12) | 342) + bp(0x21, ((342 + 639) << 12) | (342 + 527))     # scissor = whole EFB
    s += bp(0x00, ((ntev - 1) << 10) | (1 if tex else 0) | (1 << 4))                   # genmode
    s += bp(0x41, (1 << 3) | (1 << 4))                                                 # no blend, color+alpha update
    s += bp(0x40, 0) + bp(0xF3, (7 << 16) | (7 << 19))                                 # no z, alpha always passes
    s += bp(0xF6, 0 | (1 << 2)) + bp(0xF7, 2 | (3 << 2))                               # swap table 0 = RGBA (GXInit does this)
    return s

def quad(x0, y0, x1, y1, rgba, uv=False):
    s = cp(0x50, (1 << 9) | (1 << 13)) + cp(0x60, 1 if uv else 0)                     # pos direct, col0 direct, [tex0]
    s += cp(0x70, 1 | (4 << 1) | (1 << 13) | (5 << 14) | ((1 << 21) | (4 << 22) if uv else 0))   # xyz f32, rgba8, st f32
    s += struct.pack('>BH', 0x80, 4)
    for (x, y, u, v) in ((x0, y0, 0, 0), (x1, y0, 1, 0), (x1, y1, 1, 1), (x0, y1, 0, 1)):
        s += struct.pack('>3f', x, y, 0) + bytes(rgba) + (struct.pack('>2f', u, v) if uv else b'')
    return s

def copy_xfb():
    return bp(0x49, 0) + bp(0x4A, (639) | (455 << 10)) + bp(0x52, 1 << 14)

ram = bytearray(MEM1_MAP + MEM2_SIZE)
def run(stream, frames=(0,)):
    g = GP(Ram(bytes(ram)), {})
    g.targets = set(frames); g.drawing = 0 in g.targets
    g.run(stream)
    return g

# 1. a red quad from vertex colors, TEV stage 0 = RASC / RASA (d input), through ortho + viewport
tev_ras = bp(0x28, (0 << 6) | (0 << 7)) + bp(0xC0, (15 << 12) | (15 << 8) | (15 << 4) | 10 | (1 << 19)) \
          + bp(0xC1, (7 << 13) | (7 << 10) | (7 << 7) | (5 << 4) | (1 << 19))
g = run(setup() + tev_ras + quad(100, 50, 200, 150, (255, 0, 0, 255)) + copy_xfb())
img = g.frames[0][0]
check(img.shape == (456, 640, 4), f'frame size {img.shape}')
check(tuple(img[100, 150, :3]) == (255, 0, 0), f'inside the quad: {img[100, 150]}')
check(tuple(img[100, 99, :3]) == (0, 0, 0) and tuple(img[100, 200, :3]) == (0, 0, 0), 'left/right edges exact (pixel centres)')
check(tuple(img[49, 150, :3]) == (0, 0, 0) and tuple(img[50, 150, :3]) == (255, 0, 0) and tuple(img[150, 150, :3]) == (0, 0, 0), 'top/bottom edges')
check(g.frames[0][1]['tris'] == 2, 'quad = 2 triangles')

# 2. TEV lerp: d=ZERO, a=C0 (reg 1, blue), b=RASC (green), c=HALF -> half blue + half green
tev = bp(0xE2, 0) + bp(0xE3, 255) + bp(0x28, 0) \
      + bp(0xC0, (2 << 12) | (10 << 8) | (13 << 4) | 15 | (1 << 19)) + bp(0xC1, (7 << 13) | (7 << 10) | (7 << 7) | (6 << 4) | (1 << 19))
g = run(setup() + tev + quad(0, 0, 640, 456, (0, 255, 0, 255)) + copy_xfb())
px = g.frames[0][0][200, 300]
check(abs(int(px[1]) - 128) <= 1 and abs(int(px[2]) - 128) <= 1 and px[0] == 0, f'TEV lerp(C0, RASC, 1/2): {px}')

# 3. BP mask: 0xFE limits the next write to the masked bits only
g = GP(Ram(bytes(ram)), {})
g.run(bp(0x41, 0x123456) + bp(0xFE, 0x0000FF) + bp(0x41, 0xABCDEF) + bp(0x41, 0x000001))
check(g.bp[0x41] == 0x000001, 'mask applies to one write only')
g = GP(Ram(bytes(ram)), {}); g.run(bp(0x41, 0x123456) + bp(0xFE, 0x0000FF) + bp(0x41, 0xABCDEF))
check(g.bp[0x41] == 0x1234EF, f'masked write: {g.bp[0x41]:06X}')

# 4. textures: I8 4x... (8x4 block), RGB5A3 both encodings, CMPR one 8x8 block, RGBA8 4x4 block
i8 = bytes(range(32))
t = decode_texture(i8, 1, 8, 4, None)
check(t.shape == (4, 8, 4) and round(t[1, 2, 0] * 255) == 10 and round(t[3, 7, 3] * 255) == 31, 'I8 block order')
rgb5a3 = struct.pack('>HH', 0xFC00, 0x3F00) + bytes(28)
t = decode_texture(rgb5a3, 5, 4, 4, None)
check(tuple((t[0, 0] * 255).round()) == (255, 0, 0, 255), f'RGB5A3 opaque: {t[0, 0] * 255}')
check(tuple((t[0, 1] * 255).round()) == (255, 0, 0, round(3 * 255 / 7)), f'RGB5A3 3444: {t[0, 1] * 255}')
sub = struct.pack('>HH', 0xF800, 0x001F) + bytes([0b00011011] * 4)            # red/blue, indices 0 1 2 3 per row
green = struct.pack('>HH', 0x07E0, 0x001F) + bytes(4)                       # sub-block of c0 = green
white = struct.pack('>HH', 0xFFFF, 0x001F) + bytes(4)                       # c0 = white
cmpr = sub + green + white + sub                                             # TL, TR, BL, BR
t = decode_texture(cmpr, 14, 8, 8, None)
check(tuple((t[0, 0, :3] * 255).round()) == (255, 0, 0) and tuple((t[0, 1, :3] * 255).round()) == (0, 0, 255), 'CMPR c0 c1')
check(tuple((t[0, 2, :3] * 255).round()) == (170, 0, 85) and tuple((t[5, 4, :3] * 255).round()) == (255, 0, 0), 'CMPR 2/3 mix')
check(tuple((t[1, 5, :3] * 255).round()) == (0, 255, 0) and tuple((t[6, 1, :3] * 255).round()) == (255, 255, 255),
      'CMPR sub-block order TL TR BL BR')
rgba8 = bytes([0x80, 0x11] * 16) + bytes([0x22, 0x33] * 16)
t = decode_texture(rgba8, 6, 4, 4, None)
check(tuple((t[2, 3] * 255).round()) == (0x11, 0x22, 0x33, 0x80), 'RGBA8 AR/GB halves')
check(tex_bytes(14, 16, 8) == 64 and tex_bytes(6, 4, 4) == 64 and tex_bytes(0, 10, 10) == 128, 'texture sizes round up to blocks')

# 5. textured quad: I8 texture at 0x80100000 (8x4), TEV d = TEXC, sampled at the quad's texel grid
ram[0x100000:0x100020] = bytes(i * 8 for i in range(32))
tex_regs = bp(0x88, (7) | (3 << 10) | (1 << 20)) + bp(0x94, 0x00100000 >> 5) + bp(0x80, 0)
tg = xf(0x103F, 1) + xf(0x1040, (5 << 7)) + xf(0x0000 + 0, *[fu(v) for v in (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0)])
tev_t = bp(0x28, (0) | (0 << 3) | (1 << 6)) + bp(0xC0, (15 << 12) | (15 << 8) | (15 << 4) | 8 | (1 << 19)) \
        + bp(0xC1, (7 << 13) | (7 << 10) | (7 << 7) | (4 << 4) | (1 << 19))
g = run(setup(tex=True) + tg + tex_regs + tev_t + quad(0, 0, 80, 40, (255, 255, 255, 255), uv=True) + copy_xfb())
img = g.frames[0][0]
check(img[5, 5, 0] == 0 and img[5, 15, 0] == 8 and img[15, 5, 0] == 64 and img[35, 75, 0] == 31 * 8,
      f'texels by block order: {img[5, 5, 0]} {img[5, 15, 0]} {img[15, 5, 0]} {img[35, 75, 0]}')

# 6. blending: src alpha / inv src alpha over a cleared white EFB
clear = bp(0x4F, 0xFF | (0xFF << 8)) + bp(0x50, 0xFFFF) + bp(0x49, 0) + bp(0x4A, 639 | (455 << 10)) + bp(0x52, 1 << 11)
blend = bp(0x41, 1 | (1 << 3) | (1 << 4) | (4 << 8) | (5 << 5))
g = run(setup() + clear + tev_ras + blend + quad(0, 0, 10, 10, (0, 0, 0, 128)) + copy_xfb())
px = g.frames[0][0][5, 5]
check(abs(int(px[0]) - 127) <= 1, f'50% black over white: {px}')
check(tuple(g.frames[0][0][20, 20, :3]) == (255, 255, 255), 'clear colour outside')

# 7. EFB->XFB copies are counted and select the frame
g = run(setup() + copy_xfb() + tev_ras + quad(0, 0, 10, 10, (0, 255, 0, 255)) + copy_xfb(), frames=(1,))
check(g.xfb_copies == 2 and 1 in g.frames and 0 not in g.frames and g.frames[1][0][5, 5, 1] == 255, 'second frame selected')


# 9. normals: s8 direct normal = value / 64 (6 fraction bits, from memory), read with the vertex
g = GP(Ram(bytes(ram)), {})
g.run(cp(0x50, (1 << 9) | (1 << 11)) + cp(0x60, 0) + cp(0x70, 1 | (4 << 1) | (1 << 10)))
rd = g.vertex_reader(0)
vb = struct.pack('>3f', 1, 2, 3) + bytes([32, 0xE0, 64])
v = g.read_vertices(rd, vb, 0, 1)[0]
check(rd[0] == 15 and v['nrm'] == (0.5, -0.5, 1.0) and v['pos'] == (1.0, 2.0, 3.0), f'normal s8 read: {rd[0]} {v["nrm"]}')

# 10. lighting: mat * clamp(amb + sum light * diffuse); texgen from the normal (source row 1)
def lit_gp(chan, amb, extra=b''):
    g = GP(Ram(bytes(ram)), {})
    g.run(setup() + xf(0x0400, *[fu(x) for x in (1, 0, 0, 0, 1, 0, 0, 0, 1)])           # normal matrix 0 = identity
          + xf(0x100E, chan) + xf(0x100A, amb) + extra)
    return g
def vtx(nrm, col=(200, 100, 50, 255)):
    return {'pn': 0, 'tm': [0] * 8, 'pos': (0.0, 0.0, 0.0), 'nrm': nrm, 'col': [col, None], 'tex': [None] * 8}
g = lit_gp(1 | 2, 0x80808080)                                                        # lit, mat = vertex, no lights
c = g.transform([vtx((0, 0, 1))])[0][4][0]
check(c[:3] == (100, 50, 25), f'no lights: vertex color * ambient 0x80: {c}')
light0 = xf(0x0603, 0xFFFFFFFF) + xf(0x060A, fu(0), fu(0), fu(100))                  # light 0: white, at +z
g = lit_gp(1 | 2 | (1 << 2) | (2 << 7), 0x00000000, light0)                          # light 0, diffuse clamp, no attn
check(g.transform([vtx((0, 0, 1))])[0][4][0][:3] == (200, 100, 50), 'normal facing the light: full material')
check(g.transform([vtx((1, 0, 0))])[0][4][0][:3] == (0, 0, 0), 'normal at 90 degrees: ambient only (0)')
check(g.transform([vtx((0, 0, -1))])[0][4][0][:3] == (0, 0, 0), 'back side clamped to 0')
r = g.transform([vtx((0.6, 0, 0.8))])[0][4][0]
check(r[:3] == (160, 80, 40), f'cos 0.8: {r}')
g = lit_gp(1, 0, xf(0x103F, 1) + xf(0x1040, (1 << 7)))                              # texgen 0: row 1 (normal), AB11
t = g.transform([vtx((0.25, 0.5, 0.0))])[0][5][0]
check(abs(t[0] - 0.25) < 1e-6 and abs(t[1] - 0.5) < 1e-6, f'texgen from the normal: {t}')

# 11. indirect: sample (A,B,G) = (192,128,128), bias s,t,u -> (64,0,0); matrix 0 ma = 512, scale 17:
#     s offset = 64 * 512 / 8 = 4096 / 128 = 32 texels; regular coord wrapped to 0 (sw = tw = 6) -> u = 32/64
g = GP(Ram(bytes(ram)), {})
ind = [np.array([[0, 128, 128, 192]])]
mregs = [512 | (1 << 22), (0 << 22), (1 << 22)] + [0] * 6                            # s0 = 1, s1 = 0, s2 = 1 -> 17
cmd = 0 | (0 << 2) | (7 << 4) | (1 << 9) | (6 << 13) | (6 << 16)
u, v_, tr = g.indirect_coord(cmd, mregs, ind, np.array([0.3]), np.array([0.7]), 64, 4, np.zeros((1, 2)))
check(abs(u[0] - 0.5) < 1e-9 and abs(v_[0]) < 1e-9, f'indirect static matrix offset: {u} {v_}')
u, v_, _ = g.indirect_coord(cmd | (1 << 20), mregs, ind, np.array([0.3]), np.array([0.7]), 64, 4, np.array([[128.0 * 64 * 0.25, 0]]))
check(abs(u[0] - 0.75) < 1e-9, f'indirect add previous offset (fb): {u}')
u, v_, _ = g.indirect_coord((7 << 4) | (1 << 9), mregs, ind, np.array([0.3]), np.array([0.7]), 64, 4, np.zeros((1, 2)))
check(abs(u[0] - 0.8) < 1e-9 and abs(v_[0] - 0.7) < 1e-9, f'indirect without wrap keeps the regular coord: {u} {v_}')
ind3 = [np.array([[0, 128, 160, 192]])]                                               # (A,B,G) -> (64, 32, 0)
m3 = [512 | (128 << 11) | (1 << 22), 256 | (0 << 22), (1 << 22)] + [0] * 6           # ma 512, mb 128, mc 256
u, v_, _ = g.indirect_coord(cmd, m3, ind3, np.array([0.3]), np.array([0.7]), 64, 4, np.zeros((1, 2)))
check(abs(u[0] - 0.625) < 1e-9 and abs(v_[0] - 2.0) < 1e-9, f'indirect matrix rows (ma,mc,me) / (mb,md,mf): {u} {v_}')
ind2 = [np.array([[0, 128, 128, 64]])]                                                # A = 64 -> -64 after bias
u, _, _ = g.indirect_coord(cmd, mregs, ind2, np.array([0.3]), np.array([0.7]), 64, 4, np.zeros((1, 2)))
check(abs(u[0] + 0.5) < 1e-9, f'indirect negative offset: {u}')

print(f'gx_render tests: {OK} passed, {BAD} failed')
sys.exit(1 if BAD else 0)
