#!/usr/bin/env python3
"""Tests wii_gx.c (GX -> PICA translation, the 3DS GX front-end) + wii_gx_soft.c (host model of the PICA pipeline)
against gx_render.py on synthetic GP streams: every case is one frame, drawn by gx_render.py in-process and by
build/gx_replay --frames, and the pictures are compared. A case the C side reports as approximated for that frame
is not compared (counted). What this proves: the C front-end + combiner mapping compute the same pictures as
gx_render.py's GX model. NOT checked: gx_render.py against real GX hardware, wii_gx_soft.c against the real PICA
(both are from memory; the combiner buffer delay is Citra's).
Cases: every texture format (palette ones with TLUT loads), random TEV programs (1-4 stages, random inputs, bias,
sub, scale, clamp, destinations, swap tables, konst/registers), the combiner buffer, compare modes, two colored
constants, EFB -> texture copies (full and half size), indirect stages that are baked; texture change detection,
failed allocations, the linear heap model and a texture whose PICA format changes (test_wii_gx_tex.c checks the
formats themselves).
  python3 test_wii_gx.py [--replay BIN] [--seed N] [--cases N] [--keep DIR]
"""
import os, random, struct, subprocess, sys, tempfile
import numpy as np
from gx_render import GP, Ram, MEM1_MAP, MEM2_SIZE, tex_bytes

HERE = os.path.dirname(os.path.abspath(__file__))
args = sys.argv[1:]
def opt(name, default):
    return args[args.index(name) + 1] if name in args else default
REPLAY = opt('--replay', os.path.join(HERE, 'build', 'gx_replay'))
SEED = int(opt('--seed', '1'))
NRAND = int(opt('--cases', '200'))
KEEP = opt('--keep', None)
rng = random.Random(SEED)

OK = BAD = 0
def check(c, m):
    global OK, BAD
    if c: OK += 1
    else: BAD += 1; print('FAIL', m)

# ---------------------------------------------------------------- GP stream helpers (as test_gx_render.py)
def bp(reg, val): return struct.pack('>BI', 0x61, (reg << 24) | (val & 0xFFFFFF))
def cp(reg, val): return struct.pack('>BBI', 0x08, reg, val)
def xf(addr, *vals): return struct.pack('>BI', 0x10, ((len(vals) - 1) << 16) | addr) + b''.join(struct.pack('>I', v) for v in vals)
def fu(f): return struct.unpack('>I', struct.pack('>f', f))[0]

def setup(ntev=1, ntexgen=1, nind=0, H=456):
    s = xf(0x0000, *[fu(v) for v in (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0)])          # PNMTX0 = identity
    s += xf(0x1018, 0)                                                                 # MATINDEX: pos 0, tex 0
    s += xf(0x1020, *[fu(v) for v in (2 / 640, -1, -2 / H, 1, -1, 0)], 1)              # ortho: x,y in pixels
    s += xf(0x101A, *[fu(v) for v in (320, -H / 2, 16777215, 342 + 320, 342 + H / 2, 0)])  # viewport 640xH
    s += xf(0x1009, 1) + xf(0x100E, 1) + xf(0x1010, 1)                                 # 1 channel, colors from vertex
    s += xf(0x103F, ntexgen) + b''.join(xf(0x1040 + i, 5 << 7) for i in range(ntexgen))   # texgen i = vertex tex0
    s += bp(0x20, (342 << 12) | 342) + bp(0x21, ((342 + 639) << 12) | (342 + 527))     # scissor = whole EFB
    s += bp(0x00, ((ntev - 1) << 10) | ntexgen | (1 << 4) | (nind << 16))              # genmode
    s += bp(0x41, (1 << 3) | (1 << 4))                                                 # no blend, color+alpha update
    s += bp(0x40, 0) + bp(0xF3, (7 << 16) | (7 << 19))                                 # no z, alpha always passes
    s += bp(0xF6, 0 | (1 << 2)) + bp(0xF7, 2 | (3 << 2))                               # swap table 0 = RGBA
    for t in (1, 2, 3): s += bp(0xF6 + 2 * t, 0) + bp(0xF7 + 2 * t, 0)
    for i in range(16): s += bp(0x10 + i, 0)                                           # no indirect commands
    return s

def quad(x0, y0, x1, y1, cols, uv=(0, 0, 1, 1)):
    s = cp(0x50, (1 << 9) | (1 << 13)) + cp(0x60, 1)                                   # pos, col0, tex0 direct
    s += cp(0x70, 1 | (4 << 1) | (1 << 13) | (5 << 14) | (1 << 21) | (4 << 22))        # xyz f32, rgba8, st f32
    s += struct.pack('>BH', 0x80, 4)
    u0, v0, u1, v1 = uv
    for k, (x, y, u, v) in enumerate(((x0, y0, u0, v0), (x1, y0, u1, v0), (x1, y1, u1, v1), (x0, y1, u0, v1))):
        s += struct.pack('>3f', x, y, 0) + bytes(cols[k]) + struct.pack('>2f', u, v)
    return s

def copy_xfb():       # copy the XFB rectangle out, then clear it to black (a clear alone would be an EFB -> texture copy)
    return bp(0x4F, 0x00) + bp(0x50, 0x0000) + bp(0x51, 0xFFFFFF) + bp(0x49, 0) + bp(0x4A, 639 | (455 << 10)) + bp(0x52, (1 << 14) | (1 << 11))
def copy_tex(x, y, w, h, dest, half=False):
    return bp(0x49, x | (y << 10)) + bp(0x4A, (w - 1) | ((h - 1) << 10)) + bp(0x4B, (dest & 0x3FFFFFFF) >> 5) + bp(0x52, (1 << 9) if half else 0)

def texmap(i, addr, w, h, fmt, wrap=0, tlut=None):
    s = bp(0x88 + i, (w - 1) | ((h - 1) << 10) | (fmt << 20)) + bp(0x94 + i, addr >> 5) + bp(0x80 + i, wrap | (wrap << 2))
    if tlut is not None: s += bp(0x98 + i, tlut)
    return s
def load_tlut(addr, tmem, nentries):
    return bp(0x64, addr >> 5) + bp(0x65, tmem | (((nentries * 2 + 31) // 32) << 10))

def stage(s, cenv, aenv, texmap_=0, texcoord=0, texen=1, chan=7, kc=12, ka=28):
    """order (texmap, texcoord, enable, channel) + ksel + color/alpha env of TEV stage s; BP masks keep the other half"""
    o = bp(0xFE, 0xFFF << (12 * (s & 1))) + bp(0x28 + s // 2, (texmap_ | (texcoord << 3) | (texen << 6) | (chan << 7)) << (12 * (s & 1)))
    k = bp(0xFE, 0x3FF0 << (10 * (s & 1))) + bp(0xF6 + 2 * (s // 2), ((kc << 4) | (ka << 9)) << (10 * (s & 1)))
    return o + k + bp(0xC0 + 2 * s, cenv) + bp(0xC1 + 2 * s, aenv)

def cenv(a, b, c, d, bias=0, sub=0, clamp=1, scale=0, dest=0):
    return (d) | (c << 4) | (b << 8) | (a << 12) | (bias << 16) | (sub << 18) | (clamp << 19) | (scale << 20) | (dest << 22)
def aenv(a, b, c, d, bias=0, sub=0, clamp=1, scale=0, dest=0, rswap=0, tswap=0):
    return rswap | (tswap << 2) | (d << 4) | (c << 7) | (b << 10) | (a << 13) | (bias << 16) | (sub << 18) | (clamp << 19) | (scale << 20) | (dest << 22)
def reg(i, rgba, konst=False):
    r, g, b, a = [v & 0x7FF for v in rgba]
    k = (1 << 23) if konst else 0
    return bp(0xE0 + 2 * i, r | (a << 12) | k) + bp(0xE1 + 2 * i, b | (g << 12) | k)

# ---------------------------------------------------------------- RAM: textures in MEM1 from 1 MB up
RAM_USED = 8 << 20
ram = bytearray(MEM1_MAP + MEM2_SIZE)
_next = [0x00100000]
def put(data, align=32):
    a = (_next[0] + align - 1) & ~(align - 1)
    ram[a:a + len(data)] = data
    _next[0] = a + len(data)
    assert _next[0] < RAM_USED
    return a
def rnd_bytes(n): return bytes(rng.getrandbits(8) for _ in range(n))

# ---------------------------------------------------------------- cases
cases = [('(clears the EFB)', copy_xfb())]          # (name, stream bytes); frame 0 only clears
def case(name, body, ntev=1, ntexgen=1, nind=0, H=456):
    cases.append((name, setup(ntev, ntexgen, nind, H) + body + copy_xfb()))
WHITE4 = [(255, 255, 255, 255)] * 4
OFF_UV = (0.0013, 0.0021, 1.0013, 1.0021)   # 32-texel maps over 456 rows: keep pixel centers off texel edges (ties)

# 1. texture formats: color = TEXC, then a second case showing TEXA as gray
fmts = {0: 'I4', 1: 'I8', 2: 'IA4', 3: 'IA8', 4: 'RGB565', 5: 'RGB5A3', 6: 'RGBA8', 8: 'C4', 9: 'C8', 10: 'C14X2', 14: 'CMPR'}
for fmt, nm in fmts.items():
    for (w, h) in ((16, 8), (24, 12)):
        addr = put(rnd_bytes(tex_bytes(fmt, w, h)))
        body = b''
        tl = None
        if fmt in (8, 9, 10):
            n = {8: 16, 9: 256, 10: 4096}[fmt]
            pal = put(rnd_bytes(n * 2))
            tmem = rng.randrange(0, 0x200)
            pf = rng.randrange(3)
            body += load_tlut(pal, tmem, n)
            tl = tmem | (pf << 10)
        body += texmap(0, addr, w, h, fmt, tlut=tl)
        for show_alpha in (0, 1):
            st = stage(0, cenv(15, 15, 15, 9 if show_alpha else 8), aenv(7, 7, 7, 4))
            case(f'texture {nm} {w}x{h}{" alpha" if show_alpha else ""}', body + st + quad(0, 0, 640, 456, WHITE4))

# 2. random TEV programs over 3 random RGBA8 textures + per-vertex colors
KC = list(range(8)) + list(range(12, 32))       # ksel 8-11 are reserved
KA = list(range(8)) + list(range(16, 32))       # alpha: 12-15 (colors) are not valid
tex_addrs = [put(rnd_bytes(tex_bytes(6, 8, 8))) for _ in range(4)]
def rand_rgba(lo=0, hi=255): return tuple(rng.randint(lo, hi) for _ in range(4))
for n in range(NRAND):
    ns = rng.randint(1, 4)
    plain = rng.random() < 0.5                        # half the programs: no bias/sub/scale/unclamped at all
    body = b''.join(texmap(i, tex_addrs[i], 8, 8, 6) for i in range(4))
    for t in (1, 2, 3):                                     # swap tables: identity / broadcast / random
        kind = rng.randrange(3)
        sw = [0, 1, 2, 3] if kind == 0 or rng.random() < 0.5 else [rng.randrange(4)] * 3 + [rng.randrange(4)] if kind == 1 else [rng.randrange(4) for _ in range(4)]
        body += bp(0xF6 + 2 * t, sw[0] | (sw[1] << 2)) + bp(0xF7 + 2 * t, sw[2] | (sw[3] << 2))
    for i in range(4):
        body += reg(i, rand_rgba() if rng.random() > 0.05 else (rng.randint(-300, 600),) * 4)
        body += reg(i, rand_rgba(), konst=True)
    for s in range(ns):
        last = s == ns - 1
        def env_fields(nin):
            ins = [rng.randrange(nin) for _ in range(4)]
            def odd(p, *vals): return rng.choice(vals) if not plain and rng.random() < p else 0
            return dict(a=ins[0], b=ins[1], c=ins[2], d=ins[3], bias=odd(0.12, 1, 2, 3), sub=odd(0.1, 1),
                        clamp=1 - odd(0.05, 1), scale=odd(0.12, 1, 2, 3),
                        dest=0 if (last and rng.random() < 0.8) else rng.randrange(4))
        ce, ae = env_fields(16), env_fields(8)
        body += stage(s, cenv(**ce), aenv(**ae, rswap=rng.randrange(4) if rng.random() < 0.2 else 0, tswap=rng.randrange(4)),
                      texmap_=rng.randrange(3), texcoord=0, texen=1 if rng.random() < 0.85 else 0,
                      chan=rng.choice((0, 0, 0, 7)), kc=rng.choice(KC), ka=rng.choice(KA))
    cols = [rand_rgba() for _ in range(4)]
    case(f'random TEV #{n} ({ns} stages)', body + quad(0, 0, 640, 456, cols), ntev=ns)

# 3. the combiner buffer (NSMBW model shading): C2/A2 written at stage 0, read at stages 1 and 2
body = b''.join(texmap(i, tex_addrs[i], 8, 8, 6) for i in range(3)) + reg(1, (200, 180, 160, 170)) + reg(0, (40, 50, 60, 0), konst=True)
body += stage(0, cenv(15, 8, 2, 15, dest=3), aenv(7, 4, 1, 7, dest=3), texmap_=0)
body += stage(1, cenv(15, 8, 7, 14), aenv(7, 7, 7, 6), texmap_=2, kc=12, ka=28)
body += stage(2, cenv(15, 8, 6, 0), aenv(7, 7, 7, 0), texmap_=1)
case('combiner buffer: C2 read two stages later', body + quad(0, 0, 640, 456, WHITE4), ntev=3)
# ... and the TEV output is register 0 even when the last stage writes another register
body = b''.join(texmap(i, tex_addrs[i], 8, 8, 6) for i in range(2))
body += stage(0, cenv(15, 15, 15, 8), aenv(7, 7, 7, 4), texmap_=0)
body += stage(1, cenv(15, 15, 15, 8, dest=2), aenv(7, 7, 7, 4, dest=2), texmap_=1)
case('output = last stage even when it writes C1', body + quad(0, 0, 640, 456, WHITE4), ntev=2)

# 4. compare modes (GREATER: exact in 4 PICA stages): RGB8, R8, alpha; with d
for mode, nm in ((6, 'RGB8'), (0, 'R8')):
    body = texmap(0, tex_addrs[0], 8, 8, 6) + reg(1, (90, 200, 30, 120)) + reg(0, (128, 100, 160, 128), konst=True)
    sub_, scale = mode & 1, mode >> 1
    body += stage(0, cenv(8, 14, 2, 10, bias=3, sub=sub_, scale=scale), aenv(4, 6, 1, 5, bias=3, sub=0, scale=0), kc=12, ka=16, chan=0)
    case(f'TEV compare {nm} GT (+ alpha GT)', body + quad(0, 0, 640, 456, [rand_rgba() for _ in range(4)]))

# 5. two colored constants in one lerp (split into two PICA stages) + an alpha constant
body = texmap(0, tex_addrs[0], 8, 8, 6) + reg(1, (120, 30, 200, 77)) + reg(0, (81, 100, 140, 255), konst=True)
body += stage(0, cenv(14, 2, 8, 15), aenv(7, 7, 7, 6), kc=12, ka=0)
case('lerp(KONST, C0, TEX): two colored constants', body + quad(0, 0, 640, 456, WHITE4))
body = texmap(0, tex_addrs[0], 8, 8, 6) + reg(1, (191, 191, 191, 77)) + reg(0, (0, 0, 0, 0), konst=True)
body += stage(0, cenv(14, 2, 8, 15), aenv(7, 7, 7, 6), kc=12, ka=0)
case('lerp(0, gray, TEX) + alpha 1: three gray values', body + quad(0, 0, 640, 456, WHITE4))

# plain lerp(a, b, c) with two varying inputs (one INTERPOLATE), color and alpha
body = b''.join(texmap(i, tex_addrs[i], 8, 8, 6) for i in range(2))
body += stage(0, cenv(8, 10, 9, 15), aenv(4, 5, 4, 7), texmap_=0, chan=0)
body += stage(1, cenv(0, 8, 11, 15), aenv(0, 4, 5, 7), texmap_=1, chan=0)
case('lerp(TEXC, RASC, TEXA) then lerp(PREV, TEXC, RASA)', body + quad(0, 0, 640, 456, [rand_rgba() for _ in range(4)]), ntev=2)

# 6. EFB -> texture copies: draw a textured square below the XFB rectangle, copy it, sample it full screen
for half in (False, True):
    dest = put(bytes(64 * 64 * 4))
    body = texmap(0, tex_addrs[1], 8, 8, 6) + stage(0, cenv(15, 10, 8, 15), aenv(7, 7, 7, 4), chan=0)
    body += quad(0, 460, 64, 524, [rand_rgba() for _ in range(4)])
    body += copy_tex(0, 460, 64, 64, dest, half)
    sz = 32 if half else 64
    body += texmap(0, dest, sz, sz, 6) + stage(0, cenv(15, 15, 15, 8), aenv(7, 7, 7, 4))
    case(f'EFB -> texture copy{" (half)" if half else ""}', body + quad(0, 0, 640, 456, WHITE4, OFF_UV), H=528)

# 7. indirect stages baked: normal map (RGBA8 32x32) -> offset into a 64x4 I8 ramp, regular coordinate wrapped to 0
for n in range(6):
    nrm = put(rnd_bytes(tex_bytes(6, 32, 32)))
    lut = put(rnd_bytes(tex_bytes(1, 64, 4)))
    body = texmap(0, nrm, 32, 32, 6) + texmap(1, lut, 64, 4, 1, wrap=rng.choice((0, 1, 2)))
    def m11(): return rng.randint(-1023, 1023) & 0x7FF
    sc = rng.randint(12, 17)
    mtx = [m11() | (m11() << 11) | (((sc >> (2 * k)) & 3) << 22) for k in range(3)]
    mid = rng.randint(1, 3)
    body += b''.join(bp(0x06 + 3 * (mid - 1) + k, mtx[k]) for k in range(3))
    body += bp(0x27, 0) + bp(0x25, 0)                                    # IREF: stage 0 = texmap 0, texcoord 0
    cmd = 0 | (0 << 2) | (rng.randrange(8) << 4) | (mid << 9) | (6 << 13) | (6 << 16)
    body += bp(0x10, cmd) + stage(0, cenv(15, 15, 15, 8), aenv(7, 7, 7, 4), texmap_=1)
    case(f'indirect stage baked #{n}', body + quad(0, 0, 640, 456, WHITE4, OFF_UV), nind=1)

# (tolerance: gx_render.py computes in float, the PICA model in 8 bit per stage: off by 1-2 everywhere is rounding;
#  a wrong mapping shows as pixels off by > 3)
# ---------------------------------------------------------------- run both renderers
stream = b''.join(s for _, s in cases)
g = GP(Ram(bytes(ram)), {})
g.targets = set(range(len(cases))); g.drawing = True
g.run(stream)
check(g.xfb_copies == len(cases), f'gx_render frames {g.xfb_copies} != {len(cases)}')

tmp = KEEP or tempfile.mkdtemp(prefix='t_wii_gx_')
os.makedirs(tmp, exist_ok=True)
dump = os.path.join(tmp, 'stream.bin')
with open(dump, 'wb') as f:
    f.write(b'WIIGXDMP' + struct.pack('>I', 1) + struct.pack('>4I', 1, 0, 0, len(stream)) + stream)
with open(os.path.join(tmp, 'ram.bin'), 'wb') as f: f.write(ram[:RAM_USED])
fr = os.path.join(tmp, 'frames'); os.makedirs(fr, exist_ok=True)
p = subprocess.run([REPLAY, dump, os.path.join(tmp, 'ram.bin'), os.path.join(tmp, 'unused.ppm'), '--frames', fr],
                   capture_output=True, text=True)
check(p.returncode == 0, f'gx_replay failed: {p.stderr[-500:]}')
approx = {}
for line in p.stdout.splitlines():
    if line.startswith('frame '):
        k = int(line.split()[1])
        kinds = [e.strip() for e in line.split('approx', 1)[1].strip().strip('[]').split('] [') if e.strip()]
        approx[k] = [e for e in kinds if not e.startswith('7 EFB copy')]   # both sides keep EFB copies as RGBA

def read_ppm(path):
    d = open(path, 'rb').read(); parts = d.split(b'\n', 3); w, h = map(int, parts[1].split())
    return np.frombuffer(parts[3][:w * h * 3], np.uint8).reshape(h, w, 3)

compared = skipped = 0
by_kind = {}
for k, (name, _) in enumerate(cases):
    if k == 0: continue
    kind = name.split(' #')[0].split(' (')[0]
    path = os.path.join(fr, f'frame_{k:05d}.ppm')
    if k not in g.frames or not os.path.exists(path):
        check(False, f'{name}: frame missing'); continue
    if approx.get(k):
        skipped += 1; by_kind.setdefault(kind, [0, 0])[1] += 1
        check(not name.startswith(('texture', 'combiner', 'output', 'TEV compare', 'lerp', 'EFB', 'indirect')),
              f'{name}: the C side approximates a case that must be exact: {approx[k]}')
        continue
    ref = g.frames[k][0][..., :3].astype(np.int32)
    me = read_ppm(path).astype(np.int32)
    d = np.abs(ref - me)
    compared += 1; by_kind.setdefault(kind, [0, 0])[0] += 1
    far = (d.max(-1) > 3).mean()          # texel edges may land on the other side of a pixel center (float vs PICA)
    if KEEP and (far > 0.002 or d.mean() > 1.5):
        with open(os.path.join(KEEP, f'ref_{k:05d}.ppm'), 'wb') as f:
            f.write(b'P6\n640 456\n255\n' + ref.astype(np.uint8).tobytes())
    check(far <= 0.002 and d.mean() <= 1.5, f'{name}: {far * 100:.2f}% pixels off by > 3 (max {d.max()}), mean {d.mean():.3f}, worst at {np.unravel_index(d.argmax(), d.shape)}')
print(f'compared {compared} frames, {skipped} approximated by the C side (not compared): ' +
      ', '.join(f'{k} {v[0]}/{v[0] + v[1]}' for k, v in by_kind.items()))
check(by_kind.get('random TEV', [0])[0] >= NRAND // 8, 'too few random TEV programs are exact to mean anything')

# ---------------------------------------------------------------- texture change detection (sampled hash, wii_gx.c)
# 40 frames drawing one 64x64 RGBA8 texture; one byte of it changes after frame 5 (gx_replay --poke). Byte 0 is in
# a sampled word: decoded again at frame 6. Byte 4 is not: decoded again by the full hash, at most 32 frames late.
tex64 = put(rnd_bytes(tex_bytes(6, 64, 64)))
one = setup(1, 1) + texmap(0, tex64, 64, 64, 6) + stage(0, cenv(15, 15, 15, 8), aenv(7, 7, 7, 4)) + quad(0, 0, 640, 456, WHITE4) + copy_xfb()
with open(os.path.join(tmp, 'poke.bin'), 'wb') as f:
    body = one * 40
    f.write(b'WIIGXDMP' + struct.pack('>I', 1) + struct.pack('>4I', 1, 0, 0, len(body)) + body)
with open(os.path.join(tmp, 'ram.bin'), 'wb') as f: f.write(ram[:RAM_USED])
def poke_run(off):
    r = subprocess.run([REPLAY, os.path.join(tmp, 'poke.bin'), os.path.join(tmp, 'ram.bin'), '/dev/null', '--null', '64',
                        '--poke', f'5:{0x80000000 | (tex64 + off):x}:{(ram[tex64 + off] ^ 0xFF):x}'], capture_output=True, text=True)
    dec = {int(l.split()[1]): int(l.split()[3]) for l in r.stdout.splitlines() if l.startswith('frame ') and ' decoded ' in l}
    return next((k for k in sorted(dec) if dec[k] >= 2), None), dec.get(39)
first, last = poke_run(0)
check(first == 6 and last == 2, f'texture change in a sampled word: decoded again at frame {first} (want 6), total {last}')
first, last = poke_run(4)
check(first is not None and 6 <= first <= 5 + 32 and last == 2, f'texture change outside the sample: decoded again at frame {first} (want <= 37), total {last}')

# a failed texture allocation is retried on the next frame, not cached as white for good (run 12: white glyphs)
r = subprocess.run([REPLAY, os.path.join(tmp, 'poke.bin'), os.path.join(tmp, 'ram.bin'), '/dev/null', '--null', '64', '--fail-alloc', '1'],
                   capture_output=True, text=True)
fr = {int(l.split()[1]): (int(l.split()[3]), int(l.split()[5])) for l in r.stdout.splitlines() if l.startswith('frame ') and ' failed ' in l}
check(fr.get(0) == (1, 1) and fr.get(1) == (2, 1) and fr.get(39) == (2, 1),
      f'texture allocation failed in frame 0: decoded again in frame 1, then cached (decoded, failed): {fr.get(0)} {fr.get(1)} {fr.get(39)}')

# gx_replay --linear MB (3DS linear heap model, run 13 investigation): a 64x64 texture (16 KB) never fits in 10 KB
# (fails and is retried every frame), always fits in 1 MB
def lin_run(mb):
    fd = os.path.join(tmp, f'lin_{mb}'); os.makedirs(fd, exist_ok=True)
    r = subprocess.run([REPLAY, os.path.join(tmp, 'poke.bin'), os.path.join(tmp, 'ram.bin'), '/dev/null', '--frames', fd,
                        '--budget', '9', '--linear', str(mb)], capture_output=True, text=True)
    m = [l for l in r.stdout.splitlines() if l.startswith('linear model:')]
    return int(m[0].split()[2]) if m else None
n_small, n_big = lin_run(0.01), lin_run(1)
check(n_small == 40 and n_big == 0, f'--linear model: failures with 10 KB {n_small} (want 40, one per frame), with 1 MB {n_big} (want 0)')

# PICA format change (2026-12-13: textures are stored in the smallest exact PICA format): a 64x64 GX RGBA8 texture,
# grey and opaque (stored L8), gets one red byte changed after frame 5 (stored RGB8 from then on: 3x the bytes, a new
# allocation). Frames 0-5 must show the old texture, frames 6-9 the new one, as a run that starts with the new bytes.
grey = bytearray(tex_bytes(6, 64, 64))
for blk in range(len(grey) // 64):
    for i in range(16):
        v = rng.randrange(256)
        grey[blk * 64 + 2 * i] = 255; grey[blk * 64 + 2 * i + 1] = v; grey[blk * 64 + 32 + 2 * i] = v; grey[blk * 64 + 33 + 2 * i] = v
texg = put(bytes(grey))
fmt_stream = (setup(1, 1) + texmap(0, texg, 64, 64, 6) + stage(0, cenv(15, 15, 15, 8), aenv(7, 7, 7, 4)) +
              quad(0, 0, 640, 456, WHITE4) + copy_xfb()) * 10
with open(os.path.join(tmp, 'fmt.bin'), 'wb') as f:
    f.write(b'WIIGXDMP' + struct.pack('>I', 1) + struct.pack('>4I', 1, 0, 0, len(fmt_stream)) + fmt_stream)
def fmt_run(tag, ram_bytes, extra):
    with open(os.path.join(tmp, f'ram_{tag}.bin'), 'wb') as f: f.write(ram_bytes)
    fd = os.path.join(tmp, f'fmt_{tag}'); os.makedirs(fd, exist_ok=True)
    r = subprocess.run([REPLAY, os.path.join(tmp, 'fmt.bin'), os.path.join(tmp, f'ram_{tag}.bin'), '/dev/null', '--frames', fd] + extra,
                       capture_output=True, text=True)
    pics = [read_ppm(os.path.join(fd, f'frame_{k:05d}.ppm')) if os.path.exists(os.path.join(fd, f'frame_{k:05d}.ppm')) else None for k in range(10)]
    fm = [l for l in r.stdout.splitlines() if 'textures decoded by PICA format' in l]
    return r.returncode, pics, fm[0].split(':', 1)[1].split(';')[0].split() if fm else []        # "; with smaller levels N" follows
new_r = (ram[texg + 1] ^ 0x40)
rc, pics, fm = fmt_run('poke', ram[:RAM_USED], ['--poke', f'5:{0x80000000 | (texg + 1):x}:{new_r:x}'])
ram2 = bytearray(ram[:RAM_USED]); ram2[texg + 1] = new_r
rc2, ref, fm2 = fmt_run('ref', bytes(ram2), [])
ok = rc == 0 and rc2 == 0 and all(p is not None for p in pics + ref)
check(ok, f'format change: gx_replay failed ({rc}, {rc2}) or frames missing')
if ok:
    check(not np.array_equal(pics[0], ref[0]), 'format change: the changed byte must show (test setup)')
    check(all(np.array_equal(pics[k], pics[0]) for k in range(1, 6)), 'format change: frames 1-5 must show the old texture')
    check(all(np.array_equal(pics[k], ref[0]) for k in range(6, 10)), 'format change: frames 6-9 must equal a run that starts with the new bytes')
    as_dict = lambda l: {l[i]: int(l[i + 1]) for i in range(0, len(l) - 1, 2)}
    check(as_dict(fm) == {'L8': 1, 'RGB8': 1} and as_dict(fm2) == {'RGB8': 1},
          f'format change: stored L8 then RGB8 ({fm}), reference RGB8 ({fm2})')

print(f'{OK} passed, {BAD} failed')
sys.exit(1 if BAD else 0)
