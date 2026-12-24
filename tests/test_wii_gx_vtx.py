#!/usr/bin/env python3
"""Tests wii_gx.c's fast vertex path (2026-12-13) against its reference (read_vertex + transform, one vertex at a
time) on random GP streams: every vertex format the reader takes (direct / 8-bit / 16-bit index; POS 2-3 components,
NRM with NBT and NBT3, COL0/COL1 in formats 0-5, TEX0-7 with 1-2 components, all component formats and shifts,
indexed formats 5-7 read as float, PNMTX/TEXMTX bytes), ortho and perspective, color channels (vertex / register
material, ambient-only lighting with ambient from register or vertex, real lights), texgen types and rows, stq,
input form, dual texgen with and without normalize, 0-3 PICA units, arrays near the end of RAM (the per-draw range
check) and outside it (reference path), and state changes between draws: none, matrices only (XF memory, indexed
XF loads: the plan must not cache them), XF registers, CP arrays and formats, BP (TEV), EFB copies, display lists.
Draw runs (consecutive draws of one format = one backend draw): bursts of draws of 7000-9000 vertices (a run stops at
8192: without that, u16 indices would wrap), runs through display lists.
Checks: 1. gx_replay --vtx-check: every vertex of every fast draw equals the reference bit for bit and every cached
plan equals a fresh one; both paths taken. 2. --tri-hash: the triangles the backend gets (vertex bytes, in order)
equal those each GX draw should give (expanded in gx_replay, not wii_gx.c), and are the same with runs off
(--no-runs) and with the reference path (--slow-vtx); draws and triangles counted equal the generator's.
3. gx_replay --frames with the fast path on and off (--slow-vtx) and runs off: every frame and the stats equal.
4. GPU transform (2026-12-13, CIA 21): gx_xf.v.pica assembled by picasso (devkitPro; without it build/gx_xf.shbin,
without either the section is skipped) and run by the host PICA model (gx_replay --xf, wii_pica_vsh.c) against the
CPU path's vertex of every run (--xf-check: position / texcoord relative error <= 1e-4, colors equal; values past
float24's range not compared, under 5%); draws and triangles equal the generator's; GPU transform and CPU path both
exercised; five shader mutants (row, rounding, bool, normalize, q clamp) must each be caught. No picture comparison
here: the random matrices make most frames ill-conditioned (w ~ 0, vertices thousands of screens away: one ulp moves
visible edges, and the EFB carries that into later frames); pictures are compared on the game dumps instead
(tools/check_gx_xf.sh, private data).
What this does NOT check: that either path matches the GX (test_wii_gx.py compares
pictures with gx_render.py; the game dumps: tools/check_gx_xf.sh for the GPU transform, HANDOFF for the fast path), nor the PICA itself (the
host model follows Azahar's interpreter: float32; real hardware computes in float24).
Float inputs are finite (NaN payloads may differ with the order of commutative operations, which the C compiler
picks; both paths agree on every finite input).
  python3 test_wii_gx_vtx.py [--replay BIN] [--seed N] [--draws N] [--keep DIR] [--shader FILE.v.pica]
"""
import os, random, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
args = sys.argv[1:]
def opt(name, default):
    return args[args.index(name) + 1] if name in args else default
REPLAY = opt('--replay', os.path.join(HERE, 'build', 'gx_replay'))
SEED = int(opt('--seed', '1'))
NDRAWS = int(opt('--draws', '4000'))
KEEP = opt('--keep', None)
rng = random.Random(SEED)

OK = BAD = 0
def check(c, m):
    global OK, BAD
    if c: OK += 1
    else: BAD += 1; print('FAIL', m)

def bp(reg, val): return struct.pack('>BI', 0x61, (reg << 24) | (val & 0xFFFFFF))
def cp(reg, val): return struct.pack('>BBI', 0x08, reg, val & 0xFFFFFFFF)
def xf(addr, *vals):                               # at most 16 words per XF command
    out = b''
    for k in range(0, len(vals), 16):
        part = vals[k:k + 16]
        out += struct.pack('>BI', 0x10, ((len(part) - 1) << 16) | (addr + k)) + b''.join(struct.pack('>I', v & 0xFFFFFFFF) for v in part)
    return out
def fu(f): return struct.unpack('>I', struct.pack('>f', f))[0]

MEM1_MAP = 0x01E00000
RAM = bytearray(MEM1_MAP)          # gx_replay pads the rest (MEM2) with zeros
_next = [0x00100000]
def put(data, align=32):
    a = (_next[0] + align - 1) & ~(align - 1)
    RAM[a:a + len(data)] = data
    _next[0] = a + len(data)
    assert _next[0] < MEM1_MAP - 0x100000
    return a

COMP = [1, 1, 2, 2, 4, 0, 0, 0]
COLSZ = [2, 3, 4, 2, 3, 4, 0, 0]

def rfloat():
    r = rng.random()
    if r < 0.05: return 0.0
    if r < 0.08: return -0.0
    if r < 0.12: return float(rng.randint(-4, 4))
    if r < 0.14: return rng.choice((1e-12, -3e-9, 7e7, -2e9))
    return rng.uniform(-3, 3)

def comp_bytes(fmt, x):
    """one component of format fmt (0 u8, 1 s8, 2 u16, 3 s16, 4+ float) from a random choice"""
    if fmt == 0: return bytes([rng.randrange(256)])
    if fmt == 1: return bytes([rng.randrange(256)])
    if fmt in (2, 3): return struct.pack('>H', rng.randrange(65536))
    return struct.pack('>f', x)

def elem(kind, fmt, cnt):
    """one array element / direct value: kind 'pos' 'nrm' 'tex' 'col'"""
    if kind == 'col':
        return bytes(rng.randrange(256) for _ in range(COLSZ[fmt]))
    f = fmt if COMP[fmt] else 4
    scale = 1000.0 if kind == 'pos' else 1.0
    return b''.join(comp_bytes(f, rfloat() * scale) for _ in range(cnt))

# ---------------------------------------------------------------- fixed setup: textures, TEV, matrices
tex = [put(bytes(rng.randrange(256) for _ in range(16 * 16 * 4))) for _ in range(3)]
def setup_tev(ntexgen, nunits, chan):
    ntev = max(1, nunits)
    s = bp(0x00, ((ntev - 1) << 10) | ntexgen | (2 << 4))                  # genmode: ntexgen, 2 color channels
    for i in range(3):                                                     # RGBA8, sizes 1-16 (not powers of 2:
        w, h = rng.randint(1, 16), rng.randint(1, 16)                      # the s and t size factors differ)
        s += bp(0x88 + i, (w - 1) | ((h - 1) << 10) | (6 << 20)) + bp(0x94 + i, tex[i] >> 5) + bp(0x80 + i, 0)
    for st in range(ntev):
        texen = 1 if st < nunits else 0
        tc = rng.randrange(max(1, ntexgen))
        order = (st & 7) | (tc << 3) | (texen << 6) | (chan << 7)
        s += bp(0xFE, 0xFFF << (12 * (st & 1))) + bp(0x28 + st // 2, order << (12 * (st & 1)))
        if texen:                                                          # TEXC * RASC, TEXA * RASA
            s += bp(0xC0 + 2 * st, 15 | (10 << 4) | (8 << 8) | (15 << 12) | (1 << 19))
            s += bp(0xC1 + 2 * st, (7 << 4) | (5 << 7) | (4 << 10) | (7 << 13) | (1 << 19))
        else:                                                              # RASC, RASA
            s += bp(0xC0 + 2 * st, 10 | (15 << 4) | (15 << 8) | (15 << 12) | (1 << 19))
            s += bp(0xC1 + 2 * st, (5 << 4) | (7 << 7) | (7 << 10) | (7 << 13) | (1 << 19))
    return s

def rand_matrices(lo, nrows):
    return xf(lo, *[fu(rfloat()) for _ in range(nrows * 4)])

stream = bytearray()
stream += bp(0x20, (342 << 12) | 342) + bp(0x21, ((342 + 639) << 12) | (342 + 527))
stream += bp(0x41, (1 << 3) | (1 << 4)) + bp(0x40, 0) + bp(0xF3, (7 << 16) | (7 << 19))
stream += bp(0xF6, 0 | (1 << 2)) + bp(0xF7, 2 | (3 << 2))
for i in range(16): stream += bp(0x10 + i, 0)
for base in range(0, 0x100, 64): stream += rand_matrices(base, 16)    # position / texture matrices
stream += rand_matrices(0x400, 24)                                     # normal matrices (lights)
for base in range(0x500, 0x600, 64): stream += rand_matrices(base, 16) # dual (post) matrices
for i in range(8):                                                     # lights: color, A, K, position, direction
    stream += xf(0x600 + 16 * i + 3, rng.getrandbits(32), *[fu(rfloat()) for _ in range(12)])

def copy_xfb():
    w, h = rng.choice(((640, 456), (640, 528), (320, 240), (608, 456)))
    return bp(0x49, 0) + bp(0x4A, (w - 1) | ((h - 1) << 10)) + bp(0x52, (1 << 14) | (1 << 11))

# ---------------------------------------------------------------- random state
def rand_xf_state():
    s = b''
    s += xf(0x1009, rng.choice((0, 1, 1, 2, 2, 3)))
    s += xf(0x100A, rng.getrandbits(32), rng.getrandbits(32), rng.getrandbits(32), rng.getrandbits(32))   # amb0/1, mat0/1
    def ctrl():
        c = rng.randrange(2)                                               # material from vertex
        if rng.random() < 0.45:
            c |= 2                                                         # lighting on
            if rng.random() < 0.25: c |= rng.randrange(1, 16) << 2         # ... with lights
            if rng.random() < 0.08: c |= rng.randrange(1, 16) << 11
        c |= rng.randrange(2) << 6                                         # ambient from vertex
        c |= rng.randrange(4) << 7 | rng.randrange(2) << 9 | rng.randrange(2) << 10
        return c
    s += xf(0x100E, ctrl(), ctrl(), ctrl(), ctrl())
    s += xf(0x1012, 1 if rng.random() < 0.8 else 0)
    s += xf(0x1018, rng.getrandbits(30), rng.getrandbits(24))
    s += xf(0x101A, *[fu(v) for v in (rng.uniform(100, 400), rng.uniform(-300, -100), 16777215.0 * rng.uniform(0.5, 1),
                                      rng.uniform(500, 700), rng.uniform(500, 700), 16777215.0 * rng.uniform(0, 0.5))])
    s += xf(0x1020, *[fu(rfloat()) for _ in range(6)], rng.randrange(2))
    ntexgen = rng.randrange(0, 9)
    s += xf(0x103F, ntexgen)
    s += texgen_regs()
    return s, ntexgen

GAME_TG = ((1 << 1 | 1 << 2 | 1 << 7, 1 << 8), (5 << 7, 0), (1 << 1 | 1 << 2, 0))   # (info, post normalize): from
def texgen_regs():                                       # normals, stq, normalized; from TEX0; from positions, stq
    s = b''
    for i in range(8):
        if rng.random() < 0.4:
            info, nrm = rng.choice(GAME_TG)
            s += xf(0x1040 + i, info) + xf(0x1050 + i, rng.randrange(64) | nrm)
            continue
        typ = 0 if rng.random() < 0.85 else rng.choice((1, 2, 3, 4))
        row = rng.choice((0, 1, 1, 5, 5, 6, 7, 8, 12)) if rng.random() < 0.92 else rng.choice((2, 3, 4, 13, 15))
        info = (rng.randrange(2) << 1) | (rng.randrange(2) << 2) | (typ << 4) | (row << 7)
        s += xf(0x1040 + i, info)
        s += xf(0x1050 + i, rng.randrange(64) | (rng.randrange(2) << 8))
    return s

def xf_regs_only():
    """XF register writes that do not touch 0x103F (no update_state follows): the plan must be rebuilt anyway"""
    k = rng.randrange(6)
    if k == 0: return xf(0x1020, *[fu(rfloat()) for _ in range(6)], rng.randrange(2))
    if k == 1: return xf(0x101A, *[fu(v) for v in (rng.uniform(100, 400), rng.uniform(-300, -100), 16777215.0,
                                                    rng.uniform(500, 700), rng.uniform(500, 700), 0.0)])
    if k == 2: return xf(0x1018, rng.getrandbits(30), rng.getrandbits(24))
    if k == 3: return xf(0x100A, rng.getrandbits(32), rng.getrandbits(32), rng.getrandbits(32), rng.getrandbits(32))
    if k == 4: return xf(0x1012, rng.randrange(2))
    return texgen_regs()

DESC_W = (0, 1, 2, 3)
def rand_format(desc=None, avoid=-1):
    """returns (VAT slot v, cp writes for the VCD and slot v, items as (kind, attr, desc, fmt, cnt, nbt3), desc).
    desc given: the same attributes and descriptors (the VCD is global) with new component formats in another slot:
    draws of both formats can follow each other with no CP write between them (one run must not take both)."""
    v = rng.randrange(8)
    while v == avoid: v = rng.randrange(8)
    if desc is None:
        desc = (rng.random() < 0.25, [rng.random() < 0.08 for _ in range(8)],
                rng.choice((1, 2, 3, 3)) if rng.random() < 0.95 else 0, rng.choice((0, 0, 1, 2, 3, 3)),
                [rng.choice((0, 1, 2, 3)) for _ in range(2)],
                [rng.choice((0, 0, 1, 2, 3, 3)) if i < 2 else (rng.choice((0, 0, 0, 1, 3)) if rng.random() < 0.3 else 0) for i in range(8)])
    pn, tmb, pdesc, ndesc, cd, tdesc = desc
    lo = 0; hi = 0; a = 0; b = 0; c = 0
    if pn: lo |= 1
    for i in range(8):
        if tmb[i]: lo |= 1 << (1 + i)
    pcnt = rng.randrange(2); pfmt = rng.choice((0, 1, 2, 3, 4, 4)) if pdesc == 1 else rng.randrange(8); psh = rng.randrange(32) if rng.random() < 0.6 else 0
    lo |= pdesc << 9
    a |= pcnt | (pfmt << 1) | (psh << 4)
    nbt = rng.randrange(2) if ndesc else 0
    nfmt = rng.choice((1, 3, 4)) if ndesc == 1 else rng.randrange(8)
    nbt3 = rng.randrange(2) if (ndesc >= 2 and nbt) else 0
    lo |= ndesc << 11
    a |= (nbt << 9) | (nfmt << 10) | (nbt3 << 31)
    cf = [rng.randrange(6) for _ in range(2)]
    lo |= cd[0] << 13 | cd[1] << 15
    a |= cf[0] << 14 | cf[1] << 18
    tcnt = [rng.randrange(2) for _ in range(8)]
    tfmt = [(rng.choice((0, 1, 2, 3, 4)) if tdesc[i] == 1 else rng.randrange(8)) for i in range(8)]
    tsh = [rng.randrange(32) if rng.random() < 0.6 else 0 for _ in range(8)]
    for i in range(8): hi |= tdesc[i] << (2 * i)
    a |= tcnt[0] << 21 | tfmt[0] << 22 | tsh[0] << 25
    b |= tcnt[1] | tfmt[1] << 1 | tsh[1] << 4 | tcnt[2] << 9 | tfmt[2] << 10 | tsh[2] << 13 | tcnt[3] << 18 | tfmt[3] << 19 | tsh[3] << 22
    b |= tcnt[4] << 27 | tfmt[4] << 28
    c |= tsh[4] | tcnt[5] << 5 | tfmt[5] << 6 | tsh[5] << 9 | tcnt[6] << 14 | tfmt[6] << 15 | tsh[6] << 18
    c |= tcnt[7] << 23 | tfmt[7] << 24 | tsh[7] << 27
    items = []
    if lo & 1: items.append(('pn', 0, 1, 0, 1, 0))
    for i in range(8):
        if lo >> (1 + i) & 1: items.append(('tm', i, 1, 0, 1, 0))
    if pdesc: items.append(('pos', 0, pdesc, pfmt, 3 if pcnt else 2, 0))
    if ndesc: items.append(('nrm', 9 if nbt else 3, ndesc, nfmt, 3, nbt3))          # attr: components per normal
    for k in range(2):
        if cd[k]: items.append(('col', k, cd[k], cf[k], 0, 0))
    for i in range(8):
        if tdesc[i]: items.append(('tex', i, tdesc[i], tfmt[i], 2 if tcnt[i] else 1, 0))
    regs = cp(0x50, lo) + cp(0x60, hi) + cp(0x70 + v, a) + cp(0x80 + v, b) + cp(0x90 + v, c)
    return v, regs, items, desc

ARR = {'pos': 0, 'nrm': 1}
def arr_index(kind, attr): return ARR[kind] if kind in ARR else (2 + attr if kind == 'col' else 4 + attr)

def elem_size(kind, attr, fmt, cnt):
    if kind == 'col': return COLSZ[fmt]
    f = fmt if COMP[fmt] else 4
    return cnt * COMP[f]

def make_arrays(items):
    """array regs + per indexed item (base, stride, n elements, near_end)"""
    regs = b''; info = {}
    for kind, attr, desc, fmt, cnt, nbt3 in items:
        if kind in ('pn', 'tm') or desc == 1: continue
        es = elem_size(kind, attr, fmt, cnt)
        stride = es + rng.choice((0, 0, 0, 1, 2, 4, 8))
        n = 256 if desc == 2 else rng.choice((64, 300, 1000))
        data = b''.join(elem(kind, fmt, cnt) + bytes(rng.randrange(256) for _ in range(stride - es)) for _ in range(n))
        near = rng.random() < 0.1
        if near:                                   # the array ends at the end of MEM1 map: the per-draw check
            base = MEM1_MAP - len(data)
            RAM[base:base + len(data)] = data
        else:
            base = put(data, 4)
        ai = arr_index(kind, attr)
        regs += cp(0xA0 + ai, 0x80000000 | base) + cp(0xB0 + ai, stride)
        info[(kind, 0 if kind == 'nrm' else attr)] = (n, near)          # nrm: attr = 3 / 9 components (VAT)
    return regs, info

def vertex(items, info, oob):
    out = b''
    for kind, attr, desc, fmt, cnt, nbt3 in items:
        if kind == 'pn': out += bytes([rng.randrange(0, 62)]); continue
        if kind == 'tm': out += bytes([rng.randrange(0, 62) if rng.random() < 0.9 else rng.randrange(256)]); continue
        nidx = 3 if (kind == 'nrm' and attr == 9 and nbt3) else 1
        if desc == 1:
            if kind == 'nrm':
                out += elem('nrm', fmt, attr)                              # 3 or 9 (NBT) components
            else:
                out += elem(kind, fmt, cnt)
            continue
        n, near = info[(kind, 0 if kind == 'nrm' else attr)]
        for _ in range(nidx):
            i = rng.randrange(n)
            if oob and rng.random() < 0.3: i = min(n + rng.randrange(1, 20000), 65535 if desc == 3 else 255)
            out += bytes([i & 255]) if desc == 2 else struct.pack('>H', i)
    return out

# ---------------------------------------------------------------- the stream
xs, ntexgen = rand_xf_state()
stream += xs
nunits = rng.choice((0, 1, 2, 3, 3))
chan = rng.choice((0, 1, 7))
stream += setup_tev(ntexgen, nunits, chan)
fmt = None
dl_addr = None
draws = 0
want_tris = 0
bursts = 0
burst_at = [NDRAWS // 3, 2 * NDRAWS // 3]
unsplit = []                                       # (start, end) of each burst in the stream: one record each
def ntris(prim, count):
    if prim in (0x80, 0x88): return count // 4 * 2
    if prim == 0x90: return count // 3
    if prim in (0x98, 0xA0): return max(count - 2, 0)
    return 0
while draws < NDRAWS:
    r = rng.random()
    if fmt is None or r < 0.08:
        v, regs, items, desc = rand_format()
        fmt = (v, regs, items)
        aregs, info = make_arrays(items)
        stream += regs + aregs
        v2, regs2, items2, _ = rand_format(desc, v)  # the sibling (same arrays: indices stay in range)
        fmt2 = (v2, regs2, items2)
        stream += regs2
    elif r < 0.25:
        xs, ntexgen = rand_xf_state(); stream += xs
    elif r < 0.32:
        nunits = rng.choice((0, 1, 2, 3, 3)); chan = rng.choice((0, 1, 7)); stream += setup_tev(ntexgen, nunits, chan)
    elif r < 0.40:
        stream += xf_regs_only()
    elif r < 0.42:                                 # matrices only: the plan must read them live
        stream += rand_matrices(rng.choice((0, 12, 24, 0x500, 0x520)), rng.randrange(1, 4))
    elif r < 0.45:                                 # indexed XF load (op 0x20: array 12) of a position matrix
        m = put(b''.join(struct.pack('>f', rfloat()) for _ in range(12)), 4)
        stream += cp(0xAC, 0x80000000 | m) + cp(0xBC, 48)
        stream += struct.pack('>BI', 0x20, (0 << 16) | (11 << 12) | rng.choice((0, 12, 24)))
    elif r < 0.47:
        stream += copy_xfb()
    elif r < 0.48:                                 # EFB -> texture copy into texmap 1's address
        stream += bp(0x49, 0) + bp(0x4A, 7 | (7 << 10)) + bp(0x4B, (tex[1] & 0x3FFFFFFF) >> 5) + bp(0x52, 0)
    v, regs, items = fmt if rng.random() < 0.7 else fmt2
    if (burst_at and draws >= burst_at[0]) or rng.random() < 0.0008:   # a burst: 9-12 draws of 7000-9000 copies of
        if burst_at and draws >= burst_at[0]: burst_at.pop(0)          # one vertex each (cheap degenerate triangles;
        bursts += 1                                                    # distinct vertices between the draws)
        unsplit.append(len(stream))
        for _ in range(rng.randint(9, 12)):
            prim = rng.choice((0x80, 0x90, 0x98, 0xA0))
            count = rng.randint(7000, 8192) if rng.random() < 0.6 else rng.randint(8193, 9000)
            stream += struct.pack('>BH', prim | v, count) + vertex(items, info, False) * count
            draws += 1; want_tris += ntris(prim, count)
        unsplit[-1] = (unsplit[-1], len(stream))
    prim = rng.choice((0x80, 0x90, 0x98, 0x98, 0x98, 0xA0, 0xA8))
    count = rng.choice((0, 1, 2, 3, 4, 5, 7, 12, 30)) if rng.random() < 0.9 else rng.choice((127, 128, 129, 300))
    oob = rng.random() < 0.05
    body = struct.pack('>BH', prim | v, count) + b''.join(vertex(items, info, oob) for _ in range(count))
    if rng.random() < 0.05:                        # through a display list
        a = put(body + bytes(-len(body) % 32), 32)
        stream += struct.pack('>BII', 0x40, 0x80000000 | a, len(body) + (-len(body) % 32))
    else:
        stream += body
    draws += 1; want_tris += ntris(prim, count)
    if rng.random() < 0.03: stream += copy_xfb()
stream += copy_xfb()

tmp = KEEP or tempfile.mkdtemp(prefix='t_wii_gx_vtx_')
os.makedirs(tmp, exist_ok=True)
dump = os.path.join(tmp, 'stream.bin'); ramf = os.path.join(tmp, 'ram.bin')
with open(dump, 'wb') as f:                       # in records of 32-2048 bytes like the FIFO drains: draws (and runs)
    f.write(b'WIIGXDMP' + struct.pack('>I', 1))    # cut between records
    o = 0; ui = 0
    while o < len(stream):
        e = min(o + 32 * rng.randint(1, 64), len(stream))
        while ui < len(unsplit) and unsplit[ui][1] <= o: ui += 1
        if ui < len(unsplit) and unsplit[ui][0] < e: e = max(e, unsplit[ui][1])   # a burst: whole
        f.write(struct.pack('>4I', 1, 0, 0, e - o) + bytes(stream[o:e]))
        o = e
with open(ramf, 'wb') as f: f.write(RAM)

# 1. every vertex against the reference
p = subprocess.run([REPLAY, dump, ramf, '/dev/null', '--null', '64', '--vtx-check'], capture_output=True, text=True)
check(p.returncode == 0, f'gx_replay --vtx-check failed: {p.stderr[-800:]}')
path = [l for l in p.stdout.splitlines() if 'vertex path:' in l]
chk = [l for l in p.stdout.splitlines() if 'vertex check:' in l]
check(bool(path) and bool(chk), 'gx_replay printed no vertex path / check lines')
if path and chk:
    w = path[0].split()
    fast, ref = int(w[2]), int(w[4])
    bad, stale = int(chk[0].split()[2]), int(chk[0].split()[8])
    print(path[0].strip()); print(chk[0].strip())
    check(bad == 0, f'{bad} vertices of the fast path differ from the reference')
    check(stale == 0, f'{stale} draws had a stale plan')
    check(fast > 5 * NDRAWS and ref > NDRAWS, f'both paths must be exercised: fast {fast}, reference {ref}')
if p.stderr.strip(): print(p.stderr.strip()[:2000])

# 2. triangles: the index lists, runs on / off, fast / reference path; counts
check(bursts >= 2, f'only {bursts} bursts of big draws: use more --draws')
hashes = {}
for tag, extra in (('fast', []), ('noruns', ['--no-runs']), ('slow', ['--slow-vtx'])):
    r = subprocess.run([REPLAY, dump, ramf, '/dev/null', '--null', '64', '--tri-hash'] + extra, capture_output=True, text=True)
    th = [l.split() for l in r.stdout.splitlines() if l.startswith('triangle hash:')]
    gb = [l for l in r.stdout.splitlines() if l.startswith('GX backend:')]
    check(r.returncode == 0 and th and gb, f'gx_replay --tri-hash {tag} failed: {r.stderr[-300:]}')
    if not (th and gb): continue
    got, got_n, want, want_n = th[0][3], int(th[0][4][1:]), th[0][7], int(th[0][8][1:])
    check(got == want and got_n == want_n, f'{tag}: backend triangles {got} ({got_n}) differ from the draws\' {want} ({want_n})')
    w = gb[0].replace(',', '').split()
    nd, nt = int(w[w.index('draws') - 1]), int(w[w.index('triangles') - 1])
    check(nd == draws and nt == want_tris, f'{tag}: {nd} draws, {nt} triangles; the stream has {draws} draws, {want_tris} triangles')
    hashes[tag] = got
check(len(set(hashes.values())) == 1, f'triangle hashes differ: {hashes}')
print(f'triangle hash {hashes.get("fast")}: {want_tris} triangles, {bursts} bursts of big draws')

# 3. pictures and stats with the fast path on and off, runs off
outs = {}
for tag, extra in (('fast', []), ('slow', ['--slow-vtx']), ('noruns', ['--no-runs'])):
    fd = os.path.join(tmp, f'frames_{tag}'); os.makedirs(fd, exist_ok=True)
    r = subprocess.run([REPLAY, dump, ramf, '/dev/null', '--frames', fd] + extra, capture_output=True, text=True)
    check(r.returncode == 0, f'gx_replay --frames ({tag}) failed: {r.stderr[-500:]}')
    outs[tag] = (fd, [l for l in r.stdout.splitlines() if 'vertex path' not in l and '  states: ' not in l])
fa, sa = outs['fast']
na = sorted(os.listdir(fa))
for tag in ('slow', 'noruns'):
    fb, sb = outs[tag]
    nb = sorted(os.listdir(fb))
    check(na == nb and len(na) > 10, f'frame files differ ({tag}): {len(na)} vs {len(nb)}')
    same = sum(open(os.path.join(fa, n), 'rb').read() == open(os.path.join(fb, n), 'rb').read() for n in na if n in nb)
    check(same == len(na), f'{len(na) - same} of {len(na)} frames differ between the default and {tag}')
    check(sa == sb, f'stats differ between the default and {tag}: ' +
          '; '.join(f'{x} | {y}' for x, y in zip(sa, sb) if x != y)[:600])
print(f'{len(na)} frames compared, {draws} draws')

# 4. GPU transform: the real vertex shader (host PICA model) against the CPU path
SHADER = opt('--shader', os.path.join(HERE, '3ds', 'launcher', 'source', 'gx_xf.v.pica'))
PICASSO = next((os.path.join(d, 'tools', 'bin', 'picasso') for d in (os.environ.get('DEVKITPRO', ''), os.path.expanduser('~/devkitpro'), '/opt/devkitpro')
                if d and os.path.exists(os.path.join(d, 'tools', 'bin', 'picasso'))), '')
def assemble(src_text, out):
    srcf = out + '.v.pica'
    with open(srcf, 'w') as f: f.write(src_text)
    r = subprocess.run([PICASSO, '-o', out, srcf], capture_output=True, text=True)
    return r.returncode == 0 and os.path.exists(out)
def xf_run(shbin, extra=()):
    r = subprocess.run([REPLAY, dump, ramf, '/dev/null', '--null', '64', '--xf', shbin, '--xf-check'] + list(extra), capture_output=True, text=True)
    res = {'rc': r.returncode, 'out': r.stdout, 'err': r.stderr}
    for l in r.stdout.splitlines():
        w = l.replace(',', '').replace('(', ' ').replace(')', ' ').split()
        if l.startswith('xf check:'):
            res['verts'] = int(w[2])
            i = [k for k, x in enumerate(w) if x == 'over']
            res['pos_over'] = int(w[i[0] - 1]); res['tc_over'] = int(w[i[1] - 1])
            res['col_bad'] = int(w[w.index('color') + 1])
            res['skip'] = int(w[w.index('positions') - 1]) + int(w[w.index('texcoords') - 1])
        elif l.startswith('xf shader:'):
            res['shader_err'] = int(w[w.index('errors') - 2])
        elif 'GPU transform:' in l:
            res['xf_verts'] = int(w[2]); res['fallback'] = int(w[w.index('could') - 3])
        elif 'vertex path:' in l:
            res['cpu_fast'] = int(w[2]); res['cpu_ref'] = int(w[4])
        elif l.startswith('GX backend:'):
            res['draws'] = int(w[w.index('draws') - 1]); res['tris'] = int(w[w.index('triangles') - 1])
    return res
src_text = open(SHADER).read() if os.path.exists(SHADER) else None
shbin = os.path.join(tmp, 'gx_xf.shbin')
have_picasso = bool(PICASSO) and src_text is not None
if have_picasso:
    check(assemble(src_text, shbin), f'picasso could not assemble {SHADER}')
else:
    prebuilt = os.path.join(HERE, 'build', 'gx_xf.shbin')
    shbin = prebuilt if os.path.exists(prebuilt) else None
if not shbin:
    print('SKIPPED (part 4): no picasso and no build/gx_xf.shbin')
else:
    x = xf_run(shbin)
    check(x['rc'] == 0 and 'verts' in x, f'gx_replay --xf failed: {x["err"][-600:]}')
    if 'verts' in x:
        print(next(l for l in x['out'].splitlines() if l.startswith('xf check:')))
        print(next(l for l in x['out'].splitlines() if 'GPU transform:' in l).strip())
        check(x['pos_over'] == 0 and x['tc_over'] == 0 and x['col_bad'] == 0,
              f'GPU transform differs from the CPU path: {x["pos_over"]} positions, {x["tc_over"]} texcoords over 1e-4, {x["col_bad"]} colors')
        check('xf hardware rules (layout 0): 0 shader, 0 stride, 0 not finite' in x['out'], 'PICA hardware rules: ' + next((l for l in x['out'].splitlines() if l.startswith('xf hardware rules')), 'no line'))
        check(x.get('shader_err') == 0, f'shader errors (runaway / bad opcode): {x.get("shader_err")}')
        check(x['verts'] > 5 * NDRAWS, f'GPU transform barely used: {x["verts"]} vertices')
        check(x['skip'] * 20 < x['verts'], f'too many vertices out of float24 range to compare: {x["skip"]} of {x["verts"]}')
        check(x.get('cpu_fast', 0) + x.get('cpu_ref', 0) > NDRAWS, f'CPU path not exercised next to the GPU transform: {x.get("cpu_fast")} fast, {x.get("cpu_ref")} reference')
        check(x.get('draws') == draws and x.get('tris') == want_tris,
              f'--xf: {x.get("draws")} draws, {x.get("tris")} triangles; the stream has {draws} draws, {want_tris} triangles')
    # mutants: each must be caught by the vertex comparison
    if have_picasso:
        mutants = [
            ('hardware rule: output written twice', '\tmov r7, zeros\n\tjmpu !b_u0, unit1\n', '\tmov r7, zeros\n\tmov outtc0, zeros\n\tjmpu !b_u0, unit1\n'),   # CIA 28-37 (hardware run 7)
            ('position row', '\n\tdp4 r1.y, xfm[a0.x+1], r0', '\n\tdp4 r1.y, xfm[a0.x+2], r0'),       # general path (the short ones: test_wii_xf_fold)
            ('color rounding', '\tadd r2, half, r2\n', '\n'),
            ('stq bool unit 1', 'ifu b_stq1', 'ifu b_stq0'),
            ('normalize', '\t\t\trsq r6.x, r6.x\n\t\t\tmul r5.xyz, r5, r6.x\n\t\t.end\n\t\tdp4 r6.x, u1p[0], r5', '\t\t\trcp r6.x, r6.x\n\t\t\tmul r5.xyz, r5, r6.x\n\t\t.end\n\t\tdp4 r6.x, u1p[0], r5'),
            ('q clamp', 'slt r6.y, eps1, r6.x\n\tadd r6.z, -eps1, r5.z\n\tmad r6.w, r6.y, r6.z, eps1\n\trcp r6.w, r6.w\n\tmul r5.xy, r5, r6.w\n\tmul r7.xy, u2k', 'slt r6.y, eps1, r6.x\n\tadd r6.z, -eps1, r5.z\n\tmad r6.w, r6.y, r6.z, eps1\n\trcp r6.w, r5.z\n\tmul r5.xy, r5, r6.w\n\tmul r7.xy, u2k'),
        ]
        caught = 0
        for name, a, b in mutants:
            if src_text.count(a) != 1:
                check(False, f'mutant {name}: anchor not found once in the shader'); continue
            mb = os.path.join(tmp, 'mutant.shbin')
            if os.path.exists(mb): os.remove(mb)
            if not assemble(src_text.replace(a, b), mb):
                check(False, f'mutant {name}: picasso failed'); continue
            m = xf_run(mb)
            hit = m['rc'] != 0 or 'verts' not in m or m['pos_over'] or m['tc_over'] or m['col_bad'] or (name.startswith('hardware') and m.get('shader_err'))
            caught += bool(hit)
            check(hit, f'shader mutant "{name}" NOT caught by the vertex comparison')
        print(f'shader mutants: {caught} of {len(mutants)} caught')
print(f'{OK} passed, {BAD} failed')
sys.exit(1 if BAD else 0)
