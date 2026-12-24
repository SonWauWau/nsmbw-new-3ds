#!/usr/bin/env python3
"""Independent reference for wii_ps_emit: encodes instructions from Dolphin's opcode tables,
interprets random programs, and writes the expected final state.
Outputs: disasm_vectors.txt, programs.txt, progs.bin, mem.bin"""
import math, random, struct
import numpy as np
np.seterr(all='ignore')
random.seed(42)
f32 = np.float32

def s(x):  return float(f32(x))                                   # round to single
def fb(x): return struct.unpack('<I', struct.pack('<f', x))[0]
def bf(u): return struct.unpack('<f', struct.pack('<I', u))[0]

# ---------- encoders (field layout from the PowerPC/Gekko manuals, XOs from Dolphin PPCTables) ----------
def encA(op, xo, D, A, B, C, rc=0): return (op << 26) | (D << 21) | (A << 16) | (B << 11) | (C << 6) | (xo << 1) | rc
def encX(op, xo, D, A, B, rc=0):    return (op << 26) | (D << 21) | (A << 16) | (B << 11) | (xo << 1) | rc
def encPsqD(op, D, A, W, I, d):     return (op << 26) | (D << 21) | (A << 16) | (W << 15) | (I << 12) | (d & 0xFFF)
def encPsqX(xo6, D, A, B, W, I):    return (4 << 26) | (D << 21) | (A << 16) | (B << 11) | (W << 10) | (I << 7) | (xo6 << 1)
def encD(op, D, A, d):              return (op << 26) | (D << 21) | (A << 16) | (d & 0xFFFF)
def encSpr(xo, R, spr):             return (31 << 26) | (R << 21) | ((spr & 31) << 16) | ((spr >> 5) << 11) | (xo << 1)

PS_A = {  # name: (xo, operand form)
 'sum0': (10, 'DACB'), 'sum1': (11, 'DACB'), 'muls0': (12, 'DAC'), 'muls1': (13, 'DAC'),
 'madds0': (14, 'DACB'), 'madds1': (15, 'DACB'), 'div': (18, 'DAB'), 'sub': (20, 'DAB'), 'add': (21, 'DAB'),
 'sel': (23, 'DACB'), 'res': (24, 'DB'), 'mul': (25, 'DAC'), 'rsqrte': (26, 'DB'), 'msub': (28, 'DACB'),
 'madd': (29, 'DACB'), 'nmsub': (30, 'DACB'), 'nmadd': (31, 'DACB')}
PS_X = {'neg': 40, 'mr': 72, 'nabs': 136, 'abs': 264, 'merge00': 528, 'merge01': 560, 'merge10': 592, 'merge11': 624}
CROPS = {'crand': 257, 'crandc': 129, 'creqv': 289, 'crnand': 225, 'crnor': 33, 'cror': 449, 'crorc': 417, 'crxor': 193}
PS_CMP = {'ps_cmpu0': 0, 'ps_cmpo0': 32, 'ps_cmpu1': 64, 'ps_cmpo1': 96}
S59 = {'fdivs': (18, 'DAB'), 'fsubs': (20, 'DAB'), 'fadds': (21, 'DAB'), 'fres': (24, 'DB'), 'fmuls': (25, 'DAC'),
       'fmsubs': (28, 'DACB'), 'fmadds': (29, 'DACB'), 'fnmsubs': (30, 'DACB'), 'fnmadds': (31, 'DACB')}

def fdis(m, rc, form, D, A, B, C):
    m = m + ('.' if rc else '')
    return {'DAB': f'{m} f{D}, f{A}, f{B}', 'DAC': f'{m} f{D}, f{A}, f{C}',
            'DACB': f'{m} f{D}, f{A}, f{C}, f{B}', 'DB': f'{m} f{D}, f{B}'}[form]

# ---------- 1. disassembly vectors: every mnemonic, random operands ----------
def r5(): return random.randrange(32)
vec = []
for _ in range(400):
    for name, (xo, form) in PS_A.items():
        D, A, B, C, rc = r5(), r5(), r5(), r5(), random.randrange(2)
        vec.append((encA(4, xo, D, A, B, C, rc), fdis('ps_' + name, rc, form, D, A, B, C)))
    for name, xo in PS_X.items():
        D, A, B, rc = r5(), r5(), r5(), random.randrange(2)
        form = 'DAB' if name.startswith('merge') else 'DB'
        vec.append((encX(4, xo, D, A, B, rc), fdis('ps_' + name, rc, form, D, A, B, 0)))
    for name, xo in PS_CMP.items():
        crf, A, B = random.randrange(8), r5(), r5()
        vec.append((encX(4, xo, crf << 2, A, B), f'{name} cr{crf}, f{A}, f{B}'))
    A, B = r5(), r5(); vec.append((encX(4, 1014, 0, A, B), f'dcbz_l r{A}, r{B}'))
    for op, name in ((56, 'psq_l'), (57, 'psq_lu'), (60, 'psq_st'), (61, 'psq_stu')):
        D, A, W, I, d = r5(), r5(), random.randrange(2), random.randrange(8), random.randint(-2048, 2047)
        vec.append((encPsqD(op, D, A, W, I, d), f'{name} f{D}, {d}(r{A}), {W}, {I}'))
    for xo6, name in ((6, 'psq_lx'), (7, 'psq_stx'), (38, 'psq_lux'), (39, 'psq_stux')):
        D, A, B, W, I = r5(), r5(), r5(), random.randrange(2), random.randrange(8)
        vec.append((encPsqX(xo6, D, A, B, W, I), f'{name} f{D}, r{A}, r{B}, {W}, {I}'))
    for name, (xo, form) in S59.items():
        D, A, B, C, rc = r5(), r5(), r5(), r5(), random.randrange(2)
        vec.append((encA(59, xo, D, A, B, C, rc), fdis(name, rc, form, D, A, B, C)))
    D, B, rc = r5(), r5(), random.randrange(2); vec.append((encX(63, 12, D, 0, B, rc), fdis('frsp', rc, 'DB', D, 0, B, 0)))
    for op, name in ((48, 'lfs'), (49, 'lfsu')):
        D, A, d = r5(), r5(), random.randint(-32768, 32767)
        vec.append((encD(op, D, A, d), f'{name} f{D}, {d}(r{A})'))
    for xo, name in ((535, 'lfsx'), (567, 'lfsux')):
        D, A, B = r5(), r5(), r5(); vec.append((encX(31, xo, D, A, B), f'{name} f{D}, r{A}, r{B}'))
    A, B = r5(), r5(); vec.append((encX(31, 1014, 0, A, B), f'dcbz r{A}, r{B}'))
    R, q = r5(), random.randrange(8)
    vec.append((encSpr(467, R, 912 + q), f'mtspr {912 + q}, r{R}'))
    vec.append((encSpr(339, R, 912 + q), f'mfspr r{R}, {912 + q}'))
    D, A, d = r5(), r5(), random.randint(-32768, 32767)
    vec.append((encD(46, D, A, d), f'lmw r{D}, {d}(r{A})')); vec.append((encD(47, D, A, d), f'stmw r{D}, {d}(r{A})'))
    D, A, NB = r5(), r5(), r5()
    vec.append((encX(31, 597, D, A, NB), f'lswi r{D}, r{A}, {NB}')); vec.append((encX(31, 725, D, A, NB), f'stswi r{D}, r{A}, {NB}'))
    for name, xo in CROPS.items():
        bD, bA, bB = r5(), r5(), r5(); vec.append((encX(19, xo, bD, bA, bB), f'{name} {bD}, {bA}, {bB}'))
    fd, fs = random.randrange(8), random.randrange(8); vec.append((encX(19, 0, fd << 2, fs << 2, 0), f'mcrf cr{fd}, cr{fs}'))
    for xo, name in ((598, 'sync'), (854, 'eieio')): vec.append((encX(31, xo, 0, 0, 0), name))
    vec.append((encX(19, 150, 0, 0, 0), 'isync')); vec.append((0x44000002, 'sc'))
    for xo, name in ((86, 'dcbf'), (54, 'dcbst'), (470, 'dcbi'), (278, 'dcbt'), (246, 'dcbtst'), (982, 'icbi')):
        A, B = r5(), r5(); vec.append((encX(31, xo, 0, A, B), f'{name} r{A}, r{B}'))
    R = r5(); vec.append((encX(31, 83, R, 0, 0), f'mfmsr r{R}')); vec.append((encX(31, 146, R, 0, 0), f'mtmsr r{R}'))
    tb = random.choice([268, 269]); vec.append(((31 << 26) | (R << 21) | ((tb & 31) << 16) | ((tb >> 5) << 11) | (371 << 1), f'mftb r{R}, {tb}'))
    spr = random.choice([272, 273, 274, 275, 920, 921, 922, 923, 1008, 1009, 1017, 22, 26, 27])
    vec.append((encSpr(467, R, spr), f'mtspr {spr}, r{R}')); vec.append((encSpr(339, R, spr), f'mfspr r{R}, {spr}'))
# Broadway SPRs XenonRecomp doesn't know: mfctr, mfxer, mtxer
for R in (0, 3, 31):
    vec.append((encSpr(339, R, 9), f'mfctr r{R}')); vec.append((encSpr(339, R, 1), f'mfxer r{R}')); vec.append((encSpr(467, R, 1), f'mtxer r{R}'))
# instructions XenonRecomp's emitter drops silently (Xbox 360 compilers never use them)
DU = ((41, 'lhzu', 'r'), (43, 'lhau', 'r'), (45, 'sthu', 'r'), (51, 'lfdu', 'f'), (53, 'stfsu', 'f'), (55, 'stfdu', 'f'))
XU = ((119, 'lbzux', 'r'), (311, 'lhzux', 'r'), (375, 'lhaux', 'r'), (55, 'lwzux', 'r'), (247, 'stbux', 'r'), (439, 'sthux', 'r'), (695, 'stfsux', 'f'))
def rlwnm(S, A, B, mb, me, rc): return (23 << 26) | (S << 21) | (A << 16) | (B << 11) | (mb << 6) | (me << 1) | rc
def rlwimi(S, A, sh, mb, me, rc): return (20 << 26) | (S << 21) | (A << 16) | (sh << 11) | (mb << 6) | (me << 1) | rc
for _ in range(50):
    crf, A, B = random.randrange(8), r5(), r5(); vec.append((encX(63, 32, crf << 2, A, B), f'fcmpo cr{crf}, f{A}, f{B}'))
    D, B, rc = r5(), r5(), random.randrange(2); vec.append((encA(63, 26, D, 0, B, 0, rc), fdis('frsqrte', rc, 'DB', D, 0, B, 0)))
    for xo, mn in ((38, 'mtfsb1'), (70, 'mtfsb0')):
        bt, rc = r5(), random.randrange(2); vec.append((encX(63, xo, bt, 0, 0, rc), f'{mn}{"." if rc else ""} {bt}'))
    S, A, B, mb, me, rc = r5(), r5(), r5(), r5(), r5(), random.randrange(2)
    vec.append((rlwnm(S, A, B, mb, me, rc), f'rlwnm{"." if rc else ""} r{A}, r{S}, r{B}, {mb}, {me}'))
    S, A, sh, mb, me = r5(), r5(), r5(), r5(), r5()
    vec.append((rlwimi(S, A, sh, mb, me, 1), f'rlwimi. r{A}, r{S}, {sh}, {mb}, {me}'))
    vec.append((rlwimi(S, A, sh, mb, me, 0), 'NOTWII'))       # plain rlwimi: upstream's emitter is correct
    for oe in (0, 1):
        D, A, B, rc = r5(), r5(), r5(), random.randrange(2); sfx = ('o' if oe else '') + ('.' if rc else '')
        vec.append((encX(31, 10 | oe << 9, D, A, B, rc), f'addc{sfx} r{D}, r{A}, r{B}'))
        vec.append((encX(31, 200 | oe << 9, D, A, 0, rc), f'subfze{sfx} r{D}, r{A}'))
    for op, mn, k in DU:
        D, A, d = r5(), r5(), random.randint(-32768, 32767); vec.append((encD(op, D, A, d), f'{mn} {k}{D}, {d}(r{A})'))
    for xo, mn, k in XU:
        D, A, B = r5(), r5(), r5(); vec.append((encX(31, xo, D, A, B), f'{mn} {k}{D}, r{A}, r{B}'))
    D, sr = r5(), random.randrange(16)
    vec.append((encX(31, 595, D, sr, 0), f'mfsr r{D}, {sr}')); vec.append((encX(31, 210, D, sr, 0), f'mtsr {sr}, r{D}'))
for t in (0x100, 0x1FFFFFC, -4, -0x2000000):
    vec.append(((18 << 26) | (t & 0x03FFFFFC) | 3, 'bla 0x%x' % (t & 0xFFFFFFFF)))
# things that must be left to XenonRecomp
for w in (encD(14, 3, 1, 16), encX(31, 266, 3, 4, 5), encSpr(467, 3, 8), encSpr(339, 3, 8), encSpr(467, 3, 9), encX(31, 19, 3, 0, 0),
          encX(63, 72, 1, 0, 2), encD(50, 1, 3, 8), encD(52, 1, 3, 8), encX(31, 663, 1, 3, 4), encA(63, 21, 1, 2, 3, 0),
          encX(63, 0, 1 << 2, 2, 3), encD(33, 3, 1, 8), encD(37, 1, 1, -16), encX(31, 183, 3, 4, 5), encX(31, 138, 3, 4, 5),
          (18 << 26) | 0x100, (18 << 26) | 0x101, (18 << 26) | 0x102, encD(21, 3, 4, 0)):
    vec.append((w, 'NOTWII'))
for xo in (1, 2, 3, 4, 5, 8, 9, 16, 17, 19, 22, 27):          # unused opcode-4 slots (xo10 0,8,16,22 low bits taken care of below)
    pass
for xo10 in (1, 41, 100, 600, 1000):                            # unknown X-form opcode-4 encodings -> .long
    w = encX(4, xo10, 1, 2, 3)
    if (xo10 & 31) in (6, 7) or (xo10 & 31) in [v[0] for v in PS_A.values()]: continue
    vec.append((w, '.long 0x%08X' % w))
with open('disasm_vectors.txt', 'w') as f:
    for w, d in vec: f.write('%08X|%s\n' % (w, d))

# ---------- 2. random programs + reference interpreter ----------
RB, RSIZE = 0x80100000, 0x4000
TB = 0x123456789ABCDEF0
QT = [0, 4, 5, 6, 7]
RANGE = {4: (0, 255, 0xFF), 5: (0, 65535, 0xFFFF), 6: (-128, 127, 0xFF), 7: (-32768, 32767, 0xFFFF)}
def qsize(t): return {0: 4, 4: 1, 6: 1, 5: 2, 7: 2}[t]
def qexp(sc): return sc if sc < 32 else sc - 64
def rand_gqr():
    return random.choice(QT) | (random.randrange(64) << 8) | (random.choice(QT) << 16) | (random.randrange(64) << 24)
def nice():
    k = random.random()
    if k < 0.3: return s(random.randint(-500, 500))
    if k < 0.6: return s(random.uniform(-2, 2))
    if k < 0.65: return random.choice([0.0, -0.0])
    return s(random.choice([-1, 1]) * random.uniform(1, 2) * 2.0 ** random.randint(-30, 30))

class Reject(Exception): pass

class St:
    def __init__(s_): pass
    def copy(a):
        b = St(); b.p0 = a.p0[:]; b.p1 = a.p1[:]; b.r = a.r[:]; b.q = a.q[:]; b.cr = a.cr[:]; b.mem = bytearray(a.mem); b.msr = a.msr; b.spr = dict(a.spr)
        b.ca = a.ca; b.sr = a.sr[:]; b.dbl = a.dbl[:]; return b

def chk(*xs):
    for x in xs:
        if not math.isfinite(x): raise Reject()
    return xs

def mem_off(ea, n):
    o = (ea - RB) & 0xFFFFFFFF
    if o > RSIZE - n or o < 0: raise Reject()
    return o
def rd(st, ea, n): o = mem_off(ea, n); return int.from_bytes(st.mem[o:o + n], 'big')
def wr(st, ea, n, v): o = mem_off(ea, n); st.mem[o:o + n] = (v & ((1 << (8 * n)) - 1)).to_bytes(n, 'big')

def q_load_one(st, ea, t, sc):
    if t == 0:
        v = bf(rd(st, ea, 4)); chk(v); return v
    lo, hi, mask = RANGE[t]
    raw = rd(st, ea, qsize(t))
    if lo < 0 and raw > hi: raw -= mask + 1
    return float(f32(raw) * f32(2.0 ** -qexp(sc)))
def q_store_one(st, v, ea, t, sc):
    if t == 0: wr(st, ea, 4, fb(v)); return
    lo, hi, mask = RANGE[t]
    f = float(f32(v) * f32(2.0 ** qexp(sc)))
    f = min(max(f, lo), hi)
    wr(st, ea, qsize(t), int(f) & mask)

def madd(a, c, b):  return s(a * c + b)      # a*c is exact in double for single inputs
def msub(a, c, b):  return s(a * c - b)
def setp(st, d, x0, x1): chk(x0, x1); st.p0[d] = x0; st.p1[d] = x1
def setcr(st, n, a, b):
    st.cr[n] = 1 if (math.isnan(a) or math.isnan(b)) else 8 if a < b else 4 if a > b else 2

BASES = list(range(3, 13)); IDX = list(range(13, 20)); GQRSRC = list(range(20, 28)); SCRATCH = list(range(28, 32))
def fr(): return random.randrange(32)

def gen_one(st):
    """Pick a random instruction, execute it on st (may raise Reject), return encoding."""
    k = random.randrange(23)
    D, A, B, C = fr(), fr(), fr(), fr()
    rc = 1 if random.random() < 0.1 else 0
    P0, P1 = st.p0, st.p1
    if k <= 3:
        name = random.choice(list(PS_A)); xo, _ = PS_A[name]
        a0, a1, b0, b1, c0, c1 = P0[A], P1[A], P0[B], P1[B], P0[C], P1[C]
        try:
            r = {'add': (s(a0 + b0), s(a1 + b1)), 'sub': (s(a0 - b0), s(a1 - b1)), 'mul': (s(a0 * c0), s(a1 * c1)),
                 'div': (s(a0 / b0), s(a1 / b1)) if b0 != 0 and b1 != 0 else None,
                 'madd': (madd(a0, c0, b0), madd(a1, c1, b1)), 'msub': (msub(a0, c0, b0), msub(a1, c1, b1)),
                 'nmadd': (-madd(a0, c0, b0), -madd(a1, c1, b1)), 'nmsub': (-msub(a0, c0, b0), -msub(a1, c1, b1)),
                 'sum0': (s(a0 + b1), c1), 'sum1': (c0, s(a0 + b1)),
                 'muls0': (s(a0 * c0), s(a1 * c0)), 'muls1': (s(a0 * c1), s(a1 * c1)),
                 'madds0': (madd(a0, c0, b0), madd(a1, c0, b1)), 'madds1': (madd(a0, c1, b0), madd(a1, c1, b1)),
                 'sel': (c0 if a0 >= -0.0 else b0, c1 if a1 >= -0.0 else b1),
                 'res': (s(1.0 / b0), s(1.0 / b1)) if b0 != 0 and b1 != 0 else None,
                 'rsqrte': (s(1.0 / math.sqrt(b0)), s(1.0 / math.sqrt(b1))) if b0 > 0 and b1 > 0 else None}[name]
        except (ZeroDivisionError, OverflowError, ValueError):
            raise Reject()
        if r is None: raise Reject()
        setp(st, D, *r)
        if rc: st.cr[1] = 0
        return encA(4, xo, D, A, B, C, rc)
    if k == 4:
        name = random.choice(list(PS_X)); xo = PS_X[name]
        a0, a1, b0, b1 = P0[A], P1[A], P0[B], P1[B]
        r = {'neg': (-b0, -b1), 'mr': (b0, b1), 'abs': (abs(b0), abs(b1)), 'nabs': (-abs(b0), -abs(b1)),
             'merge00': (a0, b0), 'merge01': (a0, b1), 'merge10': (a1, b0), 'merge11': (a1, b1)}[name]
        setp(st, D, *r)
        if rc: st.cr[1] = 0
        return encX(4, xo, D, A, B, rc)
    if k == 5:
        name = random.choice(list(PS_CMP)); xo = PS_CMP[name]; crf = random.randrange(8)
        if xo >= 64: setcr(st, crf, P1[A], P1[B])
        else:        setcr(st, crf, P0[A], P0[B])
        return encX(4, xo, crf << 2, A, B)
    if k in (6, 7):   # psq D-form
        op = random.choice([56, 57, 60, 61]); W = random.randrange(2); I = random.randrange(8)
        A = random.choice(BASES); d = random.randint(-2048, 2047)
        ea = (st.r[A] + d) & 0xFFFFFFFF
        g = st.q[I]
        if op < 60:
            t, sc = (g >> 16) & 7, (g >> 24) & 63
            v0 = q_load_one(st, ea, t, sc); v1 = 1.0 if W else q_load_one(st, ea + qsize(t), t, sc)
            setp(st, D, v0, v1)
        else:
            t, sc = g & 7, (g >> 8) & 63
            q_store_one(st, P0[D], ea, t, sc)
            if not W: q_store_one(st, P1[D], ea + qsize(t), t, sc)
        if op & 1: st.r[A] = ea
        return encPsqD(op, D, A, W, I, d)
    if k == 8:        # psq X-form
        xo6 = random.choice([6, 7, 38, 39]); W = random.randrange(2); I = random.randrange(8)
        A = random.choice(BASES); B = random.choice(IDX)
        ea = (st.r[A] + st.r[B]) & 0xFFFFFFFF
        g = st.q[I]
        if xo6 in (6, 38):
            t, sc = (g >> 16) & 7, (g >> 24) & 63
            v0 = q_load_one(st, ea, t, sc); v1 = 1.0 if W else q_load_one(st, ea + qsize(t), t, sc)
            setp(st, D, v0, v1)
        else:
            t, sc = g & 7, (g >> 8) & 63
            q_store_one(st, P0[D], ea, t, sc)
            if not W: q_store_one(st, P1[D], ea + qsize(t), t, sc)
        if xo6 >= 38: st.r[A] = ea
        return encPsqX(xo6, D, A, B, W, I)
    if k == 9:        # single-precision scalar ops: result goes to both slots
        name = random.choice(list(S59)); xo, _ = S59[name]
        a, b, c = P0[A], P0[B], P0[C]
        try:
            v = {'fadds': lambda: s(a + b), 'fsubs': lambda: s(a - b), 'fmuls': lambda: s(a * c),
                 'fdivs': lambda: s(a / b), 'fres': lambda: s(1.0 / b),
                 'fmadds': lambda: madd(a, c, b), 'fmsubs': lambda: msub(a, c, b),
                 'fnmadds': lambda: -madd(a, c, b), 'fnmsubs': lambda: -msub(a, c, b)}[name]()
        except (ZeroDivisionError, OverflowError):
            raise Reject()
        setp(st, D, v, v)
        if rc: st.cr[1] = 0
        return encA(59, xo, D, A, B, C, rc)
    if k == 10:       # frsp / lfs family
        j = random.randrange(5)
        if j == 0:
            v = s(P0[B]); setp(st, D, v, v)
            if rc: st.cr[1] = 0
            return encX(63, 12, D, 0, B, rc)
        A = random.choice(BASES)
        if j in (1, 2):
            d = random.randint(-2048, 2047); ea = (st.r[A] + d) & 0xFFFFFFFF
            v = bf(rd(st, ea, 4)); chk(v); setp(st, D, v, v)
            if j == 2: st.r[A] = ea
            return encD(48 if j == 1 else 49, D, A, d)
        B = random.choice(IDX); ea = (st.r[A] + st.r[B]) & 0xFFFFFFFF
        v = bf(rd(st, ea, 4)); chk(v); setp(st, D, v, v)
        if j == 4: st.r[A] = ea
        return encX(31, 535 if j == 3 else 567, D, A, B)
    if k == 11:       # dcbz / dcbz_l
        A = random.choice(BASES); B = random.choice(IDX)
        ea = ((st.r[A] + st.r[B]) & 0xFFFFFFFF) & ~31
        wr(st, ea, 32, 0)
        return encX(4 if random.randrange(2) else 31, 1014, 0, A, B)
    if k == 13:       # lmw / stmw (lmw only into the scratch registers)
        A = random.choice(BASES); d = random.randint(-0x800, 0x7FF); ea = (st.r[A] + d) & 0xFFFFFFFF
        if random.randrange(2):
            D = random.choice(SCRATCH)
            vals = [rd(st, ea + 4 * i, 4) for i in range(32 - D)]
            for i, v in enumerate(vals): st.r[D + i] = v
            return encD(46, D, A, d)
        D = random.randrange(32)
        for i in range(32 - D): wr(st, ea + 4 * i, 4, st.r[D + i])
        return encD(47, D, A, d)
    if k == 14:       # lswi / stswi, including register wrap-around past r31
        A = random.choice(BASES); ea = st.r[A]
        if random.randrange(2):
            D = random.choice(SCRATCH); NB = random.randint(1, min(31, (32 - D) * 4 + 4))
            n = NB; r = D; i = 0; regs = {}
            while n:
                if i == 0: regs[r] = 0
                regs[r] |= rd(st, ea, 1) << (24 - i); ea += 1; i += 8; n -= 1
                if i == 32: i = 0; r = (r + 1) % 32
            for r, v in regs.items(): st.r[r] = v
            return encX(31, 597, D, A, NB)
        D = random.randrange(32); NB = random.randrange(32); n = NB or 32; r = D; i = 0
        while n:
            wr(st, ea, 1, (st.r[r] >> (24 - i)) & 0xFF); ea += 1; i += 8; n -= 1
            if i == 32: i = 0; r = (r + 1) % 32
        return encX(31, 725, D, A, NB)
    if k == 15:       # CR logical ops and mcrf
        if random.randrange(5) == 0:
            fd, fs = random.randrange(8), random.randrange(8); st.cr[fd] = st.cr[fs]
            return encX(19, 0, fd << 2, fs << 2, 0)
        name = random.choice(list(CROPS)); bD, bA, bB = r5(), r5(), r5()
        bit = lambda n: (st.cr[n // 4] >> (3 - n % 4)) & 1
        a, b = bit(bA), bit(bB)
        v = {'crand': a & b, 'crandc': a & (1 - b), 'creqv': 1 - (a ^ b), 'crnand': 1 - (a & b), 'crnor': 1 - (a | b),
             'cror': a | b, 'crorc': a | (1 - b), 'crxor': a ^ b}[name]
        m = 1 << (3 - bD % 4); st.cr[bD // 4] = (st.cr[bD // 4] & ~m) | (m if v else 0)
        return encX(19, CROPS[name], bD, bA, bB)
    if k == 16:       # MSR, SPRG/HID SPRs, time base, no-op barriers and cache ops
        j = random.randrange(6)
        if j == 0: R = random.choice(GQRSRC + IDX); st.msr = st.r[R]; return encX(31, 146, R, 0, 0)
        if j == 1: R = random.choice(SCRATCH); st.r[R] = st.msr; return encX(31, 83, R, 0, 0)
        if j == 2:
            spr = random.choice([272, 273, 274, 275, 1008, 1009, 921]); R = random.choice(GQRSRC + IDX)
            st.spr[spr] = st.r[R]; return encSpr(467, R, spr)
        if j == 3:
            spr = random.choice([272, 273, 274, 275, 1008, 1009, 921]); R = random.choice(SCRATCH)
            st.r[R] = st.spr.get(spr, 0); return encSpr(339, R, spr)
        if j == 4:
            tb = random.choice([268, 269]); R = random.choice(SCRATCH)
            st.r[R] = TB & 0xFFFFFFFF if tb == 268 else TB >> 32
            return (31 << 26) | (R << 21) | ((tb & 31) << 16) | ((tb >> 5) << 11) | (371 << 1)
        return random.choice([encX(31, 598, 0, 0, 0), encX(31, 854, 0, 0, 0), encX(19, 150, 0, 0, 0),
                              encX(31, random.choice([86, 54, 470, 278, 246, 982]), 0, r5(), r5())])
    M = 0xFFFFFFFF
    def cr0(v):
        v = v - (1 << 32) if v & 0x80000000 else v
        st.cr[0] = 8 if v < 0 else 4 if v > 0 else 2      # so = xer.so = 0 (no OE in programs)
    if k == 18:       # integer update loads/stores
        j = random.randrange(9); A = random.choice(BASES)
        if j < 3:
            op, mn, _ = ((41, 'lhzu', 0), (43, 'lhau', 0), (45, 'sthu', 0))[j]; d = random.randint(-0x800, 0x7FF)
            ea = (st.r[A] + d) & M; w = encD(op, 0, A, d)
        else:
            xo = (119, 311, 375, 55, 247, 439)[j - 3]; B = random.choice(IDX)
            ea = (st.r[A] + st.r[B]) & M; w = encX(31, xo, 0, A, B)
        kind = ('lhz', 'lha', 'sth', 'lbz', 'lhz', 'lha', 'lwz', 'stb', 'sth')[j]
        if kind.startswith('st'):
            D = fr(); n = 1 if kind == 'stb' else 2; wr(st, ea, n, st.r[D])
        else:
            D = random.choice(SCRATCH); n = {'lbz': 1, 'lhz': 2, 'lha': 2, 'lwz': 4}[kind]; v = rd(st, ea, n)
            if kind == 'lha' and v & 0x8000: v = (v - 0x10000) & M
            st.r[D] = v
        st.r[A] = ea
        return w | (D << 21)
    if k == 19:       # fcmpo / rlwnm
        if random.randrange(2):
            crf = random.randrange(8); setcr(st, crf, P0[A], P0[B]); return encX(63, 32, crf << 2, A, B)
        S, B, A = r5(), r5(), random.choice(SCRATCH); mb, me = r5(), r5()
        n = st.r[B] & 31; v = ((st.r[S] << n) | (st.r[S] >> ((32 - n) & 31))) & M
        mask = (M >> mb) & (~(M >> (me + 1)) & M if me < 31 else M) if mb <= me else (M >> mb) | (~(M >> (me + 1)) & M if me < 31 else M)
        st.r[A] = v & mask
        if rc: cr0(st.r[A])
        return rlwnm(S, A, B, mb, me, rc)
    if k == 20:       # addc / subfze (carry in XER)
        D = random.choice(SCRATCH); a = st.r[A]
        if random.randrange(2):
            t = a + st.r[B]; st.ca = t >> 32; st.r[D] = t & M; w = encX(31, 10, D, A, B, rc)
        else:
            t = (~a & M) + st.ca; st.ca = t >> 32; st.r[D] = t & M; w = encX(31, 200, D, A, 0, rc)
        if rc: cr0(st.r[D])
        return w
    if k == 22:       # rlwimi. (always Rc=1: only the dotted form is ours)
        S, A = r5(), random.choice(SCRATCH); sh, mb, me = r5(), r5(), r5()
        v = ((st.r[S] << sh) | (st.r[S] >> ((32 - sh) & 31))) & M
        mask = (M >> mb) & (~(M >> (me + 1)) & M if me < 31 else M) if mb <= me else (M >> mb) | (~(M >> (me + 1)) & M if me < 31 else M)
        st.r[A] = (v & mask) | (st.r[A] & ~mask & M)
        cr0(st.r[A])
        return rlwimi(S, A, sh, mb, me, 1)
    if k == 21:       # segment registers, double/single update stores, lfdu
        j = random.randrange(6)
        if j == 0: sr = random.randrange(16); S = r5(); st.sr[sr] = st.r[S]; return encX(31, 210, S, sr, 0)
        if j == 1: sr = random.randrange(16); D = random.choice(SCRATCH); st.r[D] = st.sr[sr]; return encX(31, 595, D, sr, 0)
        A = random.choice(BASES)
        if j == 2:
            d = random.randint(-0x800, 0x7FF); ea = (st.r[A] + d) & M
            wr(st, ea, 8, struct.unpack('>Q', struct.pack('>d', P0[D]))[0]); st.r[A] = ea; st.dbl.append(ea)
            return encD(55, D, A, d)
        if j == 3:
            B = random.choice(IDX); ea = (st.r[A] + st.r[B]) & M
            wr(st, ea, 4, fb(P0[D])); st.r[A] = ea
            return encX(31, 695, D, A, B)
        if j == 5:
            d = random.randint(-0x800, 0x7FF); ea = (st.r[A] + d) & M
            wr(st, ea, 4, fb(P0[D])); st.r[A] = ea
            return encD(53, D, A, d)
        if not st.dbl: raise Reject()
        ea = random.choice(st.dbl); d = ea - st.r[A]
        if not -0x8000 <= d <= 0x7FFF: raise Reject()
        v = struct.unpack('>d', rd(st, ea, 8).to_bytes(8, 'big'))[0]
        chk(v)
        if s(v) != v: raise Reject()
        st.p0[D] = v; st.r[A] = ea
        return encD(51, D, A, d)
    # k == 12 or 17: GQR moves
    q = random.randrange(8)
    if random.randrange(2):
        R = random.choice(GQRSRC); st.q[q] = st.r[R]; return encSpr(467, R, 912 + q)
    R = random.choice(SCRATCH); st.r[R] = st.q[q]; return encSpr(339, R, 912 + q)

def fnv(b):
    h = 0xcbf29ce484222325
    for x in b: h = ((h ^ x) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h

NPROG, NINS = 300, 48
progs_txt, progs_bin, mem_bin, mem_final = [], bytearray(), bytearray(), bytearray()
for p in range(NPROG):
    st = St()
    st.p0 = [nice() for _ in range(32)]; st.p1 = [nice() for _ in range(32)]
    st.r = [0] * 32
    for i in BASES: st.r[i] = RB + random.randrange(0x1000, 0x3000)
    for i in IDX:   st.r[i] = random.randint(-0x300, 0x300) & 0xFFFFFFFF
    for i in GQRSRC: st.r[i] = rand_gqr()
    st.q = [rand_gqr() for _ in range(8)]
    st.cr = [0] * 8
    st.msr = 0; st.spr = {}
    st.ca = random.randrange(2); st.sr = [0] * 16; st.dbl = []
    ca0 = st.ca
    st.mem = bytearray()
    for _ in range(RSIZE // 4): st.mem += fb(nice()).to_bytes(4, 'big')
    init = (st.p0[:], st.p1[:], st.r[:], st.q[:], bytes(st.mem))
    words = []
    while len(words) < NINS:
        trial = st.copy()
        try:
            w = gen_one(trial)
        except Reject:
            continue
        st = trial; words.append(w)
    progs_txt.append('P %d' % p); progs_txt += ['%08X' % w for w in words]
    rec = [fb(x) for x in init[0]] + [fb(x) for x in init[1]] + init[2] + init[3]
    h = fnv(st.mem)
    rec += [fb(x) for x in st.p0] + [fb(x) for x in st.p1] + st.r + st.cr + st.q + [h & 0xFFFFFFFF, h >> 32]
    rec += [ca0, st.ca] + st.sr
    assert len(rec) == 236
    progs_bin += struct.pack('<236I', *rec)
    mem_bin += init[4]
    mem_final += bytes(st.mem)
open('programs.txt', 'w').write('\n'.join(progs_txt) + '\n')
open('progs.bin', 'wb').write(progs_bin)
open('mem.bin', 'wb').write(mem_bin)
open('mem_final.bin', 'wb').write(mem_final)
print('disasm vectors:', len(vec), ' programs:', NPROG, 'x', NINS, 'instructions')
