#!/usr/bin/env python3
"""Whole-program optimizer for the recompiled code: ppc/*.cpp -> ppc_opt/*.cpp (same functions, same file names).

Why: XenonRecomp keeps every guest register in memory (PPCContext). Every guest instruction then loads and stores ctx
fields, every compare stores four flags, and no C++ compiler may drop those stores, because any call could read them.
Here the registers a function uses become C++ locals, and only what a callee can really read, or a caller can really
read after the return, goes through ctx. Callee-saved registers (r14-r31, f14-f31) and the link register are not saved
to the guest stack any more: the C++ locals of the caller survive a call by themselves.

How it knows: data flow over all functions together, no guesses about single functions:
  may_use[F]   registers F (or something it calls) may read before writing them  -> written back before a call
  may_def[F]   registers F may change                                             -> re-read after a call if still needed
  must_def[F]  registers F writes on every path
  live_out[F]  registers some caller may read after F returns                      -> written back at F's returns
Calls with an unknown target (bctrl, hooks in nsmbw_hle.cpp) use the PowerPC EABI: arguments r3-r10 f1-f13 cr1, results
r3 r4 f1, everything volatile may change, r14-r31 f14-f31 cr2-cr4 r1 survive; plus whatever the analysis finds that any
function reads beyond that (printed as "extra").
r2 and r13 never change after the start code: constants.
Functions that do not fit (idle hook, context switch code, functions that set r1/r2/r13) keep the old ctx code ("opaque").

What differs from ppc/ on purpose: the guest stack no longer holds saved registers / return addresses, and ctx.lr is stale
(unless --keep-lr, for profiling builds: guest stack walks need it). Everything else must be identical:
tools/lockstep.sh compares the RAM of both builds frame by frame.
Guest memory: wii_fast.h forms (address + constant, no range test) unless --checked; accesses that can be hardware
registers keep the checked forms (access_kinds, fast_checked.txt).
Calls (2026-12-23): a function that other functions call by name also exists as fast_sub_X: it gets the registers it really reads as C++
parameters (up to four of r3 r4 r5 r1 .., eight of f1-f8) and returns r3 (or f1); everything else still goes through ctx. sub_X, for calls through
a pointer, from the runtime and from opaque functions, takes them from ctx and calls it. After a call, the volatile registers other than r3 r4 f1
hold garbage (PowerPC EABI): a later CALL that may read them does not make them needed, only a statement of the function itself does.
WII_CX (wii_ctxreg.h): how ctx gets to a called function (parameter, or a fixed register of the 3DS's processor).
  ppc_opt.py [--in ppc] [--out ppc_opt] [--checked] [--keep-lr] [--poison] [--stats FILE] [--only-opaque REGEX] [--no-hints] [--no-params] [--no-inline] [--no-frames]"""
import sys, os, re, glob, multiprocessing as mp

A = sys.argv[1:]
def opt(n, d=None):
    if n in A: return A[A.index(n) + 1]
    return d
IN, OUT = opt('--in', 'ppc'), opt('--out', 'ppc_opt')
KEEP_LR, POISON = '--keep-lr' in A, '--poison' in A
FAST = '--checked' not in A      # guest RAM without range tests (wii_fast.h, needs -DWII_FLAT_RAM)
CHECKED = set()                  # fast_checked.txt
FORCE_OPAQUE = opt('--only-opaque')
R13, R2 = 0x8042F680, 0x80433080
# which way the branches usually go (tools/branch_hints.py): for the compiler only
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import branch_hints
_T = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '3ds', 'launcher', 'branch_hints.txt')
HINTS = branch_hints.load(_T) if os.path.exists(_T) and '--no-hints' not in A else None
# Functions with a callee-saved register that is set only in some cases of a switch / if and read afterwards. On the other cases the
# Wii reads whatever its caller had there: a compiler leftover, read by hand (2026-12-22) to be cases that do not happen:
#   802821E0 (sound: speaker volumes) channel > 1 or output mode > 3; 80082BE0 (tile layer) layer state > 3; 801C78D0 (GX texture
#   setup) more than 4 indirect stages. Here such a register gets a fixed value (--unset N: another one, for tools/lockstep.sh), so the
#   functions need not stay in ctx code. The list must match what the data flow finds.
UNSET = {'sub_802821E0': 'f18 f19 f20 f21 f22 f23 f26 f27', 'sub_80082BE0': 'r25', 'sub_801C78D0': 'r24 r25'}
UNSET_VALUE = int(opt('--unset', '0'), 0)

# Functions that read more than r3 / f1 after a call through a pointer, read by hand (2026-12-23). None of them takes a 64-bit result:
#   80184F20 802AE190 rely on a tiny virtual function leaving r4 and f2 alone: the re-read from ctx gives what they had there before the call.
#   The others hand the register on to a function that does not use it, or only read it on another way through the function.
# So a function does not put them into ctx at its end for the sake of unknown callers. The list must match what the data flow finds.
LEFT = {'sub_801769B0', 'sub_80184F20', 'sub_801D5990', 'sub_801F09A0', 'sub_80229F30', 'sub_8029D340', 'sub_802AE190', 'sub_802BB660', 'sub_819C6700'}

# ---- register bits ----
def G(i): return 1 << i
def F0(i): return 1 << (32 + i)
def F1(i): return 1 << (64 + i)
CRB = {'lt': 0, 'gt': 1, 'eq': 2, 'so': 3, 'un': 3}
def CRf(i, b): return 1 << (96 + 4 * i + b)
def CRall(i): return 15 << (96 + 4 * i)
CA, CTR, LR = 1 << 128, 1 << 129, 1 << 130
ALL = (1 << 131) - 1
CONST = G(2) | G(13)
def rng(f, a, b):
    m = 0
    for i in range(a, b + 1): m |= f(i)
    return m
SAVED = rng(G, 14, 31) | rng(F0, 14, 31) | rng(F1, 14, 31) | CRall(2) | CRall(3) | CRall(4)
ABI_ARGS = rng(G, 1, 1) | rng(G, 3, 10) | rng(F0, 1, 13) | rng(F1, 1, 13) | CRf(1, 2)
ABI_DEF = ALL & ~SAVED & ~G(1) & ~CONST
RES = G(3) | G(4) | F0(1) | F1(1)                          # what a call can leave for the next one
LRET = G(1) | G(3) | F0(1)                                 # what a caller the analysis does not see may read
PARAMS = '--no-params' not in A
MOCK = opt('--mock')      # test_ppc_opt_fuzz.py: made-up functions, the hooks are in that file; no lists read by hand
FRAMES = '--no-frames' not in A and not KEEP_LR      # guest stack walks (profiling builds) need the chain
NOTRACK = CONST | (LR if not KEEP_LR else 0)
def names(m):
    o = []
    for i in range(32):
        if m & G(i): o.append(f'r{i}')
    for i in range(32):
        if m & F0(i): o.append(f'f{i}')
        if m & F1(i): o.append(f'f{i}.ps1')
    for i in range(8):
        for k in 'lt gt eq so'.split():
            if m & CRf(i, CRB[k]): o.append(f'cr{i}.{k}')
    if m & CA: o.append('ca')
    if m & CTR: o.append('ctr')
    if m & LR: o.append('lr')
    return ' '.join(o)

# ---- one statement: registers read / written ----
TOK = re.compile(r'(&?)ctx\.(?:(r|f|cr)(\d+)|(ctr|lr)\b|xer\.(ca)\b)(?:\.(\w+))?')
PS2 = {  # sources of wii_ps_X(d, ...) as (ps0, ps1) use
    'muls0': ('11', '10'), 'muls1': ('11', '01'), 'madds0': ('11', '10', '11'), 'madds1': ('11', '01', '11'),
    'sum0': ('10', '01', '01'), 'sum1': ('10', '10', '01'),
    'merge00': ('10', '10'), 'merge01': ('10', '01'), 'merge10': ('01', '10'), 'merge11': ('01', '01')}
MFCR = re.compile(r'^ctx\.r(\d+)\.u64 \|= ctx\.cr(\d)\.\w+ \? 0x[0-9A-Fa-f]+ : 0;$')
MFCR1 = re.compile(r'^ctx\.r(\d+)\.u64 = ctx\.cr(\d)\.lt \? 0x80000000 : 0;$')
CALLN = re.compile(r'(wii_ps[q]?_\w+)\(((?:&ctx\.f\d+(?:, )?)+)([^;]*)')
def use_def(s, _c={}):
    """(use, def) of a statement; def only counts complete writes (a partial write is a use of the rest)"""
    r = _c.get(s)
    if r is not None: return r
    m = MFCR.match(s)
    if m:                                   # |= one flag: mfcr as a whole; flags this function never set are don't-care bits
        r = _c[s] = (G(int(m.group(1))), G(int(m.group(1)))); return r
    u = d = 0
    m = MFCR1.match(s)
    if m: r = _c[s] = (0, G(int(m.group(1)))); return r
    for m in CALLN.finditer(s):
        fn, regs, rest = m.group(1), [int(x) for x in re.findall(r'f(\d+)', m.group(2))], m.group(3)
        if fn.startswith('wii_psq_store'):
            w = rest.split(',')[1].strip()
            u |= F0(regs[0]) | (0 if w == '1' else F1(regs[0]))
        elif fn.startswith('wii_psq_load') or fn == 'wii_ps_fill':
            d |= F0(regs[0]) | F1(regs[0])
        else:
            how = PS2.get(fn[7:], ('11',) * (len(regs) - 1))
            assert len(how) == len(regs) - 1, s
            for x, h in zip(regs[1:], how):
                if h[0] == '1': u |= F0(x)
                if h[1] == '1': u |= F1(x)
            d |= F0(regs[0]) | F1(regs[0])
    for m in TOK.finditer(s):
        if m.group(1): continue
        kind, n, sp, ca, fld = m.group(2), m.group(3), m.group(4), m.group(5), m.group(6)
        if kind == 'cr' and fld == 'compare': d |= CRall(int(n)); continue
        if kind == 'r': bit = G(int(n))
        elif kind == 'f': bit = F1(int(n)) if fld == 'ps1' else F0(int(n))
        elif kind == 'cr': bit = CRf(int(n), CRB[fld])
        elif sp == 'ctr': bit = CTR
        elif sp == 'lr': bit = LR
        else: bit = CA
        after = s[m.end():]
        if re.match(r'\s*=(?!=)', after):
            assert not (kind == 'f' and fld in ('u32', 's32')), s
            d |= bit
        elif re.match(r'\s*\|=', after) or s[max(0, m.start() - 2):m.start()] == '--': u |= bit; d |= bit
        else: u |= bit
    r = _c[s] = (u & ~NOTRACK, d & ~NOTRACK)
    return r

# ---- parsing ----
CALL = re.compile(r'^(?:ctx\.lr = \w+; )?(sub_[0-9A-F]{8}|_xstart)\(ctx, base\);$')
ICALL = re.compile(r'PPC_CALL_INDIRECT_FUNC\(')
IFGOTO = re.compile(r'^if \((.*)\) goto (\w+);$')
IFRET = re.compile(r'^if \((.*)\) return;$')
SETLR = re.compile(r'^ctx\.lr = 0x[0-9A-Fa-f]+;$')
FUNC = re.compile(r'^PPC_FUNC_IMPL\(__imp__(\w+)\) \{$')
# statement kinds
S, CALLK, IC, GOTO, IFG, RET, IFR, IFB, CLOSE, SWITCH, CASE, TRAP, LABEL, IFC = range(14)

class Fn:
    __slots__ = ('name', 'st', 'kind', 'arg', 'opaque', 'why', 'blocks', 'removed', 'order', 'garb')

def classify(s):
    if s.endswith(':') and s.startswith('loc_'): return LABEL, s[:-1]
    m = CALL.match(s)
    if m: return CALLK, m.group(1)
    if ICALL.search(s): return IC, None
    if s.startswith('goto '): return GOTO, s[5:-1]
    m = IFGOTO.match(s)
    if m: return IFG, m.group(2)
    if s == 'return;': return RET, None
    if IFRET.match(s): return IFR, None
    if s.startswith('switch ('): return SWITCH, None
    if s.startswith('case ') or s == 'default:': return CASE, None
    if s.startswith('if (') and s.endswith('{'): return IFB, None
    if s == '}': return CLOSE, None
    if '__builtin_trap();' in s or s == '__builtin_unreachable();': return TRAP, None
    assert not s.startswith('if (ctx') and 'goto ' not in s and 'return' not in s, s
    return S, None

def parse_file(path):
    """-> list of ('text', str) | Fn"""
    out, f = [], None
    for line in open(path):
        if f is None:
            m = FUNC.match(line)
            if not m: out.append(line); continue
            f = Fn(); f.name = m.group(1); f.st = []; f.kind = []; f.arg = []; f.opaque = False; f.why = ''; f.removed = set(); f.garb = 0
            continue
        if line == '}\n': out.append(f); f = None; continue
        s = line.strip()
        if FAST and f.name in LC_FNS and s.endswith(LC_CONST): s = s.replace(LC_CONST, LC_ALIAS); f.why = 'lc'
        if not s or s.startswith('//') or s == 'PPC_FUNC_PROLOGUE();' or s == 'ctx.fpscr.disableFlushMode();': continue
        k, a = classify(s)
        f.st.append(s); f.kind.append(k); f.arg.append(a)
    return out

def build_blocks(f):
    """blocks = [first, last+1, successors]; successor -1 = return (the statement itself stays in the block)"""
    n = len(f.st); k, a = f.kind, f.arg
    lead = {0}; label = {}
    stack = []; closes = {}; switch_targets = {}
    for i in range(n):
        if k[i] == LABEL: lead.add(i); label[a[i]] = i
        elif k[i] in (GOTO, RET, TRAP, IFG, IFR, IFB, SWITCH, CLOSE, CASE): lead.add(i + 1)
        if k[i] in (CASE, CLOSE): lead.add(i)
        if k[i] in (IFB, SWITCH): stack.append(i)
        if k[i] == CLOSE: closes[stack.pop()] = i
        if k[i] == GOTO and stack and k[stack[-1]] == SWITCH: switch_targets.setdefault(stack[-1], []).append(a[i])
    lead = sorted(x for x in lead if x < n); idx = {x: j for j, x in enumerate(lead)}
    B = []
    for j, b in enumerate(lead):
        e = lead[j + 1] if j + 1 < len(lead) else n
        t = k[e - 1]; nxt = [j + 1] if e < n else [-1]
        if t == GOTO: su = [idx[label[a[e - 1]]]]
        elif t in (RET,): su = [-1]
        elif t == TRAP: su = []
        elif t == IFG: su = nxt + [idx[label[a[e - 1]]]]
        elif t == IFR: su = nxt + [-1]
        elif t == IFB: su = nxt + ([idx[closes[e - 1]]] if closes[e - 1] in idx else [-1])
        elif t == SWITCH: su = [idx[label[x]] for x in switch_targets[e - 1]]
        else: su = nxt
        B.append([b, e, su])
    f.blocks = B

# ---- save / restore of r14-r31, f14-f31, lr ----
SAVE_G = re.compile(r'^PPC_STORE_U32(?:_INL)?\(ctx\.r1\.u32 \+ (-?\d+), ctx\.r(\d+)\.u32\);$')
REST_G = re.compile(r'^ctx\.r(\d+)\.u64 = PPC_LOAD_U32(?:_INL)?\(ctx\.r1\.u32 \+ (-?\d+)\);$')
SAVE_F = re.compile(r'^PPC_STORE_U64(?:_INL)?\(ctx\.r1\.u32 \+ (-?\d+), ctx\.f(\d+)\.u64\);$')
REST_F = re.compile(r'^ctx\.f(\d+)\.u64 = PPC_LOAD_U64(?:_INL)?\(ctx\.r1\.u32 \+ (-?\d+)\);$')
SAVE_P = re.compile(r'^\{ uint32_t ea = ctx\.r1\.u32 \+ \((-?\d+)\); wii_psq_store(?:_inl)?\(&ctx\.f(\d+), ea, 0, ctx\.gqr\[0\]\); \}$')
REST_P = re.compile(r'^\{ uint32_t ea = ctx\.r1\.u32 \+ \((-?\d+)\); wii_psq_load(?:_inl)?\(&ctx\.f(\d+), ea, 0, ctx\.gqr\[0\]\); \}$')
R1SLOT = re.compile(r'ctx\.r1\.u32 \+ \(?(-?\d+)\)?')
MFLR = re.compile(r'^ctx\.r(\d+)\.u64 = ctx\.lr;$')
MTLR = re.compile(r'^ctx\.lr = ctx\.r(\d+)\.u64;$')
FRAG = []
HELPER = {}   # sub_X -> ('s'|'r', bits): filled by find_helpers
def find_helpers(fns):
    """_savegpr_N / _restgpr_N / _savefpr_N / _restfpr_N: rows of stores / loads at fixed offsets from r11, then blr"""
    h = {}
    for f in fns.values():
        st = f.st
        if len(st) < 2 or st[-1] != 'return;': continue
        m0 = 0; kind = None
        for s in st[:-1]:
            m = re.match(r'^PPC_STORE_U(32|64)(?:_INL)?\(ctx\.r11\.u32 \+ -(\d+), ctx\.([rf])(\d+)\.u\d+\);$', s)
            q = re.match(r'^ctx\.([rf])(\d+)\.u64 = PPC_LOAD_U(32|64)(?:_INL)?\(ctx\.r11\.u32 \+ -(\d+)\);$', s)
            if m: t, c, n, size, off = 's', m.group(3), int(m.group(4)), int(m.group(1)) // 8, int(m.group(2))
            elif q: t, c, n, size, off = 'r', q.group(1), int(q.group(2)), int(q.group(3)) // 8, int(q.group(4))
            else: kind = None; break
            if (kind and kind != t) or off != (32 - n) * size or (c == 'f') != (size == 8): kind = None; break
            kind = t; m0 |= G(n) if c == 'r' else F0(n)
        if kind: h[f.name] = (kind, m0)
    return h

def flow_fwd(f, gen_kill, may=True):
    """forward bit data flow; gen_kill(i) -> (gen, kill) per statement; returns state before each block"""
    B = f.blocks; n = len(B); IN_ = [0] * n; done = [False] * n; work = [0]; done[0] = True
    T = []
    for b, e, _ in B:
        g = 0; k = 0
        for i in range(b, e):
            gi, ki = gen_kill(i); g = (g & ~ki) | gi; k = (k | ki) & ~gi | 0
        T.append((g, k))
    while work:
        j = work.pop(); g, k = T[j]; o = (IN_[j] & ~k) | g
        for s in B[j][2]:
            if s < 0: continue
            v = IN_[s] | o
            if v != IN_[s] or not done[s]: IN_[s] = v; done[s] = True; work.append(s)
    return IN_, done

def live_local(f, ud, live_ret):
    """backward liveness inside f; ud(i) -> (use, def); returns live-out per block"""
    B = f.blocks; n = len(B); T = []
    pred = [[] for _ in B]
    for j, (b, e, su) in enumerate(B):
        u = d = 0
        for i in range(e - 1, b - 1, -1):
            ui, di = ud(i); u = (u & ~di) | ui; d |= di
        T.append((u, d))
        for s in su:
            if s >= 0: pred[s].append(j)
    INb = [0] * n; OUTb = [0] * n; work = list(range(n)); inw = [True] * n
    while work:
        j = work.pop(); inw[j] = False
        o = 0
        for s in B[j][2]: o |= live_ret if s < 0 else INb[s]
        OUTb[j] = o; v = T[j][0] | (o & ~T[j][1])
        if v != INb[j]:
            INb[j] = v
            for p in pred[j]:
                if not inw[p]: inw[p] = True; work.append(p)
    return INb, OUTb

def strip_saves(f):
    """marks save/restore statements of callee-saved registers and of lr that nothing else can see"""
    st, k = f.st, f.kind; n = len(st)
    saves, rests, slots = {}, {}, {}          # bit -> [(i, slot)]
    for i, s in enumerate(st):
        if 'ctx.r1.' in s:
            size = 1 if '_U8' in s or '_u8(' in s else 2 if '_U16' in s or '_u16(' in s else 4 if '_U32' in s or 'bits(wii_load_u32' in s or 'bits_hot(wii_load_u32' in s else 8
            for x in R1SLOT.findall(s):
                for y in range(int(x), int(x) + size): slots.setdefault(y, []).append(i)
        m = SAVE_G.match(s)
        if m and int(m.group(2)) >= 14: saves.setdefault(G(int(m.group(2))), []).append((i, int(m.group(1)), 4)); continue
        m = REST_G.match(s)
        if m and int(m.group(1)) >= 14: rests.setdefault(G(int(m.group(1))), []).append((i, int(m.group(2)), 4)); continue
        m = SAVE_F.match(s)
        if m and int(m.group(2)) >= 14: saves.setdefault(F0(int(m.group(2))), []).append((i, int(m.group(1)), 8)); continue
        m = REST_F.match(s)
        if m and int(m.group(1)) >= 14: rests.setdefault(F0(int(m.group(1))), []).append((i, int(m.group(2)), 8)); continue
        m = SAVE_P.match(s)
        if m and int(m.group(2)) >= 14: saves.setdefault(F1(int(m.group(2))), []).append((i, int(m.group(1)), 8)); continue
        m = REST_P.match(s)
        if m and int(m.group(2)) >= 14: rests.setdefault(F1(int(m.group(2))), []).append((i, int(m.group(1)), 8)); continue
        if k[i] == CALLK and f.arg[i] in HELPER:
            t, bits = HELPER[f.arg[i]]
            while bits:
                b = bits & -bits; bits ^= b
                (saves if t == 's' else rests).setdefault(b, []).append((i, None, 0))
    if not saves and not any(MFLR.match(s) for s in st): return
    # the save slot is where the register is stored first (in text order); other stores and loads of it are ordinary spills
    for b in list(saves):
        sl = min(saves[b])[1]
        saves[b] = [x for x in saves[b] if x[1] == sl]
        rests[b] = [x for x in rests.get(b, []) if x[1] == sl]
    for b in list(rests):
        if b not in saves: del rests[b]
    cand = 0
    for b, sv in saves.items():
        rs = rests.get(b, [])
        own = {i for i, _, _ in sv + rs}
        sl = {x for _, x, _ in sv + rs}
        if None in sl:
            if len(sl) == 1: cand |= b
            continue
        if len(sl) != 1: continue
        x, size = sv[0][1], sv[0][2]
        # a psq slot (x, x+4) of f.ps1 is written as a pair: ps0 part is the same register's single copy
        if any(i not in own for y in range(x, x + size) for i in slots.get(y, [])): continue
        cand |= b
    # helpers save rows: a register is only removable if the whole row is
    def ud_orig(i):
        if k[i] == CALLK and f.arg[i] in HELPER: t, b = HELPER[f.arg[i]]; return (b, 0) if t == 's' else (0, b)
        return use_def(st[i])
    rest_at, save_at = {}, {}
    for b, l in rests.items():
        for i, _, _ in l: rest_at[i] = rest_at.get(i, 0) | b
    for b, l in saves.items():
        for i, _, _ in l: save_at[i] = save_at.get(i, 0) | b
    # (4)+(1): modified since entry and not restored
    def gk(i):
        if i in rest_at: return 0, rest_at[i] | (F0(0) and 0)
        u, d = ud_orig(i); return d & SAVED, 0
    # the psq restore also writes ps0, then lfd restores ps0: treat ps0 written by a ps1 restore as restored-to-be
    IN_, done = flow_fwd(f, gk)
    bad = 0
    for j, (b, e, su) in enumerate(f.blocks):
        if not done[j]: continue
        m = IN_[j]
        for i in range(b, e):
            if i in save_at: bad |= m & save_at[i]
            g, ki = gk(i); m = (m & ~ki) | g
        if -1 in su: bad |= m
    cand &= ~bad
    # (2)+(3): without the saves and restores no use may see the entry value or a restored one
    def removed_set(c):
        r = set()
        for i in set(save_at) | set(rest_at):
            bits = save_at.get(i, 0) | rest_at.get(i, 0)
            if bits & ~c == 0: r.add(i)
        return r
    while cand:
        rm = removed_set(cand)
        IL, OL = live_local(f, lambda i: (0, 0) if i in rm else ud_orig(i), 0)
        bad = IL[0] & cand if f.blocks else 0
        # Saved at the start, restored at the end, and on some way through the function read before it is set: a local variable without a value
        # there (mostly a way that is never taken). What the caller had in the register is as good as anything; emit() takes what is in ctx.
        garb = bad & ~true_reads(f, bad); bad &= ~garb
        for j, (b, e, su) in enumerate(f.blocks):
            l = OL[j]
            for i in range(e - 1, b - 1, -1):
                if i in rm: bad |= l & rest_at.get(i, 0); continue
                u, d = ud_orig(i); l = (l & ~d) | u
        rows = 0
        for i in set(save_at) | set(rest_at):      # a partly removable statement keeps all its registers
            bits = save_at.get(i, 0) | rest_at.get(i, 0)
            if bits & ~cand: rows |= bits & cand
        bad |= rows
        if not bad: break
        cand &= ~bad
    if cand: f.removed |= removed_set(cand); f.garb = garb & cand
    # lr: mflr rA; stw rA,N(r1) ... lwz rA,N(r1); mtlr rA
    if not KEEP_LR:
        for b, e, _ in f.blocks:
            for i in range(b, e):
                m = MFLR.match(st[i])
                if m:
                    ra = m.group(1); users = []; ok = True
                    for j in range(i + 1, e):
                        if j in f.removed: continue
                        u, d = ud_orig(j)
                        if u & G(int(ra)):
                            q = SAVE_G.match(st[j])
                            if q and q.group(2) == ra: users.append((j, int(q.group(1))))
                            else: ok = False; break
                        if d & G(int(ra)): break
                    else:
                        ok = ok and k[e - 1] in (RET, TRAP) if False else ok and e < n   # may be live into the next block: checked below
                        OLr = live_local(f, lambda x: (0, 0) if x in f.removed else ud_orig(x), 0)[1]
                        if OLr[[q for q, B in enumerate(f.blocks) if B[0] == b][0]] & G(int(ra)): ok = False
                    if ok and len(users) == 1:
                        j, slot = users[0]
                        others = [x for x in slots.get(slot, []) if x != j]
                        # every other access to the slot must be the reload that goes to lr
                        good = True; rel = []
                        for x in others:
                            q = REST_G.match(st[x])
                            if not q: good = False; break
                            y = x + 1
                            while y < n and not (use_def(st[y])[0] | use_def(st[y])[1]) & G(int(q.group(1))) and not MTLR.match(st[y]) and k[y] in (S, CALLK): y += 1
                            if y < n and MTLR.match(st[y]) and MTLR.match(st[y]).group(1) == q.group(1): rel += [x, y]
                            else: good = False; break
                        if good: f.removed |= {i, j} | set(rel)

def only_removed(f, own):
    """every callee-saved register f writes is one whose save and restore were removed (so f gives it back)"""
    given = 0
    for i in f.removed:
        for x, s in ((SAVE_G, G), (SAVE_F, F0), (SAVE_P, F1)):
            m = x.match(f.st[i])
            if m and int(m.group(2)) >= 14: given |= s(int(m.group(2)))
        if f.kind[i] == CALLK: given |= HELPER[f.arg[i]][1]
    w = 0
    for i in range(len(f.st)): w |= own(i)[1] & SAVED
    given |= (given & rng(F0, 14, 31)) << 32      # stfd only: ps1 of a callee-saved register is lost on the Wii as well, so no caller uses it
    return not (w & ~given)
def true_reads(f, rd):
    """callee-saved registers f reads without saving and restoring them itself, loosely matched: a code fragment or assembly"""
    sv, rs = {}, {}
    for s in f.st:
        for x, g, i, j in ((SAVE_G, G, 2, 1), (SAVE_F, F0, 2, 1), (SAVE_P, F1, 2, 1)):
            m = x.match(s)
            if m: sv.setdefault(g(int(m.group(i))), set()).add(m.group(j))
        for x, g, i, j in ((REST_G, G, 1, 2), (REST_F, F0, 1, 2), (REST_P, F1, 2, 1)):
            m = x.match(s)
            if m: rs.setdefault(g(int(m.group(i))), set()).add(m.group(j))
    t = [0, 0]
    for k, a in zip(f.kind, f.arg):
        if k == CALLK and a in HELPER: t[HELPER[a][0] == 'r'] |= HELPER[a][1]
    for b in sv:
        if sv[b] & rs.get(b, set()): t[0] |= b; t[1] |= b
    return rd & ~(t[0] & t[1])

# ---- whole-program summaries ----
# Two kinds of reads are followed side by side: A = by a statement of the function itself (exact), B = by a function it calls (bits shifted by W).
# B ends at every earlier call that may change the register: what that one left there is garbage for a compiler.
W = 131
def low(m): return (m | m >> W) & ALL
def ud2(f, i, use, md, yd):
    if i in f.removed: return 0, 0
    k = f.kind[i]
    if k in (CALLK, IC):
        g = f.arg[i] if k == CALLK else None
        u, d = use_def(f.st[i]) if k == IC else (0, 0)
        return u | (use[g] & ~NOTRACK) << W, d | md[g] & ~NOTRACK | ((d | yd[g] | md[g]) & ~NOTRACK) << W
    u, d = use_def(f.st[i]); return u, d | d << W

def summarize(fns, hooks, callers):
    """mu: may read, or hand on to an unknown function (must be in ctx or a parameter); tu: reads itself, or a known callee does (worth a parameter);
    ru: like tu, and the registers a call result can be in as far as unknown functions may take them; md must write; yd may write"""
    mu = {n: 0 for n in fns}; tu = dict(mu); ru = dict(mu); md = {n: ALL for n in fns}; yd = {n: 0 for n in fns}
    for n in list(mu):
        if n in hooks: mu[n], ru[n], md[n], yd[n] = ABI_ARGS, G(3) | G(4) | F0(1), 0, ABI_DEF
    mu[None], tu[None], ru[None], md[None], yd[None] = ABI_ARGS, 0, G(3) | F0(1), 0, ABI_DEF
    work = [n for n in fns if n not in hooks]; inw = set(work)
    rounds = 0
    while work:
        n = work.pop(); inw.discard(n); f = fns[n]; rounds += 1
        u = [low(live_local(f, lambda i: ud2(f, i, x, md, yd), 0)[0][0]) & ~SAVED if f.blocks else 0 for x in (mu, tu, ru)]
        # must-def: forward, intersection
        B = f.blocks; T = []; y = 0
        for b, e, su in B:
            d = 0
            for i in range(b, e):
                if i in f.removed: continue
                if f.kind[i] == CALLK: y |= yd[f.arg[i]]
                elif f.kind[i] == IC: y |= yd[None]
                x = ud2(f, i, mu, md, yd)[1] & ALL; d |= x; y |= x
            T.append(d)
        ins = [None] * len(B); m = ALL
        if B:
            ins[0] = 0; w = [0]
            while w:
                j = w.pop(); o = ins[j] | T[j]
                for s in B[j][2]:
                    if s < 0: m &= o
                    else:
                        v = o if ins[s] is None else ins[s] & o
                        if v != ins[s]: ins[s] = v; w.append(s)
        y &= ~(G(1) if not r1_odd(f) else 0) & ~SAVED
        m &= y
        new = (u[0] | mu[n], u[1] | tu[n], u[2] | ru[n], m & md[n], y | yd[n])
        if new != (mu[n], tu[n], ru[n], md[n], yd[n]):
            mu[n], tu[n], ru[n], md[n], yd[n] = new
            for c in callers.get(n, ()):
                if c not in inw and c not in hooks: inw.add(c); work.append(c)
    return mu, tu, ru, md, yd, rounds

# ---- parameters ----
ORDER = [3, 4, 5, 1, 6, 7, 8, 9, 10, 0, 11, 12]
class Sig:
    """fast_sub_X: g, fp = the registers it gets by value, ret = 'r3', 'f1' or None, bits = all of g and fp; r1 = it may leave another r1 in ctx"""
    __slots__ = ('g', 'fp', 'ret', 'retbit', 'bits', 'r1')
    def ctype(self): return {'r3': 'uint32_t', 'f1': 'double', None: 'void'}[self.ret]
    def params(self): return [f'uint32_t r{i}' for i in self.g] + [f'double p{i}' for i in self.fp]
    def decl(self, n): p = self.params(); return f'WII_FN({self.ctype()}, {n}, ({"WII_CXP_ " + ", ".join(p) if p else "WII_CXP"}))'
    def call(self, n, args): return f'{"inl" if n in INL else "fast"}_{n}({"WII_CX_ " + ", ".join(args) if args else "WII_CX"})'
# Small functions without calls (list walks, getters): a third of all calls of a frame. Their text goes into the callers. Only those that the call
# traces have (3ds/launcher/func_order.txt), so that code nobody runs does not grow.
INL = set()
INL_MOST = 10                    # statements
_U = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '3ds', 'launcher', 'func_order.txt')
USED = {'sub_' + l.strip() for l in open(_U) if l[0] != '#'} if os.path.exists(_U) and '--no-inline' not in A else set()
def small(f): return (f.name in USED or MOCK) and not any(k in (CALLK, IC, SWITCH) for k in f.kind) and sum(k != LABEL for i, k in enumerate(f.kind) if i not in f.removed) <= INL_MOST

# ---- the guest's stack frame ----
R1DOWN = re.compile(r'^ea = -\d+ \+ ctx\.r1\.u32;$'); R1CHAIN = re.compile(r'^PPC_STORE_U32(?:_INL)?\(ea, ctx\.r1\.u32\);$'); R1UP = re.compile(r'^ctx\.r1\.s64 = ctx\.r1\.s64 \+ \d+;$')
R1TOP = re.compile(r'^ctx\.r11\.s64 = ctx\.r1\.s64 \+ \d+;$'); R1USE = re.compile(r'\bctx\.r1\.(?:(?:u32|s64) \+ \(?(-?\d+))?')
def frames(fns, hooks, callers):
    """Marks what only keeps the guest's stack frame going. (1) The store of the caller's r1 at 0(r1): only stack walkers read it (the game's own crash
    screens, asked for by nothing here), or the function itself (then it stays). (2) r1 as a whole where neither the function nor anything it
    calls has something on the stack: then nobody asks it for r1 either (summarize), and it is no parameter."""
    chain, need = 0, set(); down = {}
    r11 = {n for n, f in fns.items() if f.blocks and live_local(f, lambda i: (0, 0) if i in f.removed or f.kind[i] == CALLK else use_def(f.st[i]), 0)[0][0] & G(11)}
    work = list(r11)                                      # functions that may read r11 as they find it, and all above them
    while work:
        for c in callers.get(work.pop(), ()):
            if c not in r11: r11.add(c); work.append(c)
    for n, f in fns.items():
        if f.opaque or n in hooks or n in HELPER: need.add(n); continue
        st, own, odd, l = f.st, set(), False, []
        for i, s in enumerate(st):
            if i in f.removed: continue
            if f.kind[i] == IC: need.add(n)
            if f.kind[i] in (CALLK, IC) or not use_def(s)[0] & G(1) and not use_def(s)[1] & G(1): continue
            if R1DOWN.match(s) and i + 2 < len(st) and R1CHAIN.match(st[i + 1]) and st[i + 2] == 'ctx.r1.u32 = ea;': l.append(i + 1); own |= {i, i + 1, i + 2}
            elif i in own: pass
            elif R1UP.match(s): own.add(i)
            elif R1TOP.match(s) and n not in r11 and not any(x not in f.removed and not R1TOP.match(t) and (use_def(t)[0] | use_def(t)[1]) & G(11) for x, t in enumerate(st)): own.add(i)
            else:
                need.add(n)
                if any(x.group(1) is None or int(x.group(1)) < 8 for x in R1USE.finditer(s)): odd = True
        if not odd: f.removed |= set(l); chain += len(l)
        down[n] = own
    work = [n for n in need]
    while work:
        for c in callers.get(work.pop(), ()):
            if c not in need: need.add(c); work.append(c)
    for n, own in down.items():
        if n not in need: fns[n].removed |= own
    print(f'stack frames: {chain} without the back chain, {sum(n not in need and bool(o) for n, o in down.items())} functions without a frame')

def signatures(fns, hooks, callers, tu, md, yd, lo):
    sig = {}
    for n, f in fns.items():
        if f.opaque or n in hooks or n in HELPER or not PARAMS or not any(not fns[c].opaque for c in callers.get(n, ())): continue
        q = Sig(); q.ret = 'r3' if lo[n] & yd[n] & G(3) else 'f1' if lo[n] & yd[n] & F0(1) else None
        q.retbit = {'r3': G(3), 'f1': F0(1), None: 0}[q.ret]
        t = tu[n] | q.retbit & ~md[n]                       # not written on every way: the old value is the result there
        q.g = [i for i in ORDER if t & G(i)][:4]; q.fp = [i for i in range(1, 9) if t & F0(i)]
        q.bits = 0
        for i in q.g: q.bits |= G(i)
        for i in q.fp: q.bits |= F0(i)
        if q.ret or q.bits: sig[n] = q
    for n, q in sig.items(): q.r1 = any(k == IC or k == CALLK and i not in fns[n].removed and fns[n].arg[i] not in sig for i, k in enumerate(fns[n].kind))
    work = [n for n in sig if sig[n].r1]
    while work:
        for c in callers.get(work.pop(), ()):
            if c in sig and not sig[c].r1: sig[c].r1 = True; work.append(c)
    return sig

R1OK = re.compile(r'^(ctx\.r1\.u32 = ea;|ctx\.r1\.s64 = ctx\.r1\.s64 \+ -?\d+;|ctx\.r1\.u64 = PPC_LOAD_U32(_INL)?\(ctx\.r1\.u32 \+ 0\);|ctx\.r1\.u64 = ctx\.r\d+\.u64;|ctx\.r1\.u64 = ctx\.r1\.u64 \+ ctx\.r\d+\.u64;|.*wii_store_u32(_hot)?\(ea, ctx\.r1\.u32\); ctx\.r1\.u32 = ea; \})$')
def r1_odd(f, _c={}):
    r = _c.get(f.name)
    if r is None:
        r = _c[f.name] = any(use_def(s)[1] & G(1) and not R1OK.match(s) for s in f.st)
    return r

# ---- output ----
def rewrite(s):
    """ctx registers -> locals"""
    s = re.sub(r'ctx\.r13\.\w+', f'0x{R13:08X}u', s); s = re.sub(r'ctx\.r2\.\w+', f'0x{R2:08X}u', s)
    def gpr(m):
        n, fld = m.group(1), m.group(2)
        return {'u64': f'r{n}', 's64': f'r{n}', 'u32': f'r{n}', 's32': f'int32_t(r{n})', 'u16': f'uint16_t(r{n})',
                's16': f'int16_t(r{n})', 'u8': f'uint8_t(r{n})', 's8': f'int8_t(r{n})'}[fld]
    s = re.sub(r'^ctx\.r(\d+)\.s32 = ', r'ctx.r\1.u32 = ', s)
    s = re.sub(r'(\{|;) ctx\.r(\d+)\.s32 = ', r'\1 ctx.r\2.u32 = ', s)
    s = re.sub(r'ctx\.r(\d+)\.(\w+)', gpr, s)
    m = re.match(r'^ctx\.f(\d+)\.(u64|s64) = (.*);$', s)
    if m: s = f'f{m.group(1)}.ps0 = wii_bits_f64((uint64_t)({m.group(3)}));'
    m = re.match(r'^(\{ uint32_t ea = [^;]*; )ctx\.f(\d+)\.u64 = ([^;]*);(.*)$', s)
    if m: s = f'{m.group(1)}f{m.group(2)}.ps0 = wii_bits_f64({m.group(3)});{m.group(4)}'
    s = re.sub(r'ctx\.f(\d+)\.(u64|s64)', r'wii_f64_bits(f\1.ps0)', s)
    s = re.sub(r'ctx\.f(\d+)\.(u32|s32)', r'(uint32_t)wii_f64_bits(f\1.ps0)', s)
    s = re.sub(r'ctx\.f(\d+)\.f64', r'f\1.ps0', s)
    s = re.sub(r'ctx\.f(\d+)\b', r'f\1', s)
    s = re.sub(r'ctx\.cr(\d)\.', r'cr\1.', s)
    s = re.sub(r'ctx\.ctr\.\w+', 'ctr', s)
    s = s.replace('ctx.xer.ca', 'ca')
    if KEEP_LR: s = re.sub(r'ctx\.lr\b', 'ctx.lr', s)
    return s

def calltext(s):
    """a call that goes through ctx"""
    return s.replace('(ctx, base)', '(WII_CX)').replace('PPC_CALL_INDIRECT_FUNC(', 'WII_CALL_PTR(')

def moves(m, store):
    """statements that copy the registers in m from locals to ctx (store) or back"""
    o = []
    def cp(l, c): o.append(f'{c} = {l};' if store else f'{l} = {c};')
    for i in range(32):
        if m & G(i): cp(f'r{i}', f'ctx.r{i}.u32')
    for i in range(32):
        if m & F0(i): cp(f'f{i}.ps0', f'ctx.f{i}.ps0')
        if m & F1(i): cp(f'f{i}.ps1', f'ctx.f{i}.ps1')
    for i in range(8):
        for b in ('lt', 'gt', 'eq', 'so'):
            if m & CRf(i, CRB[b]): cp(f'cr{i}.{b}', f'ctx.cr{i}.{b}')
    if m & CA: cp('ca', 'ctx.xer.ca')
    if m & CTR: cp('ctr', 'ctx.ctr.u32')
    return o

# ---- guest RAM access without range tests (wii_fast.h) ----
HWLO, HWHI = 0xC0000000, 0xE1000000
LC_FNS = {'sub_801AC5D0', 'sub_801AC6E0', 'sub_80250230', 'sub_80250710', 'sub_8025A520'}   # 0xE0000000 = locked cache here, read by hand
LC_CONST, LC_ALIAS = '.s64 = -536870912;', f'.s64 = {0x85200000 - (1 << 32)};'              # WII_LC_ALIAS (wii_mem.h)
HWVARS = set()                   # offsets from r13 of globals that hold a hardware address (__cpReg, __peReg, ...)
WGPIPE = 0xCC008000
MEMOP = re.compile(r'\b(?:PPC_(LOAD|STORE)_U(\d+)(?:_INL)?|wii_(load|store)_u(\d+)(?:_hot)?|wii_psq_(load|store)(?:_inl)?)\(')
ASSIGN = re.compile(r'(?:ctx\.r(\d+)\.\w+|\b(ea)) (\|?=) ([^;]*);')
def is_hw(x): return x == 'T' or isinstance(x, int) and HWLO <= x < HWHI
def ev(e, v):
    """value of an integer expression over ctx.rN / ea: an int, 'T' (comes from a hardware constant) or None (ordinary)"""
    e = e.strip()
    if MEMOP.search(e):
        m = re.fullmatch(r'PPC_LOAD_U32(?:_INL)?\(ctx\.r13\.u32 \+ (-?\d+)\)', e)
        return 'T' if m and int(m.group(1)) in HWVARS else None
    if re.fullmatch(r'\(?-?\d+\)?', e): return int(e.strip('()')) & 0xFFFFFFFF
    m = re.fullmatch(r'ctx\.r(\d+)\.(?:u|s)(?:32|64)', e)
    if m: return v.get(int(m.group(1)))
    if e == 'ea': return v.get('ea')
    m = re.fullmatch(r'(ctx\.r\d+\.\w+|ea|-?\d+) ([+|]) (\(?-?\d+\)?|ctx\.r\d+\.\w+)', e)
    if m:
        a, b = ev(m.group(1), v), ev(m.group(3), v)
        if a is not None and b is not None and 'T' not in (a, b): return (a + b if m.group(2) == '+' else a | b) & 0xFFFFFFFF
        for x in (a, b):
            if isinstance(x, int) and 0x40000000 <= x < 0x80000000 or isinstance(x, int) and 0xC0000000 <= x < HWHI: return 'T'   # cached -> uncached
    for x in re.finditer(r'ctx\.r(\d+)\.|\b(ea)\b', e):
        w = v.get('ea' if x.group(2) else int(x.group(1)))
        if w == 'T' or isinstance(w, int) and HWLO <= w < HWHI: return 'T'
    return None
def ea_split(s, i):
    """the first argument that starts at s[i]"""
    d, j = 0, i
    while True:
        c = s[j]
        if c == '(': d += 1
        elif c == ')':
            if d == 0: return s[i:j]
            d -= 1
        elif c == ',' and d == 0: return s[i:j]
        j += 1
STG = re.compile(r'^PPC_STORE_U32(?:_INL)?\(ctx\.r13\.u32 \+ (-?\d+), ctx\.r(\d+)\.u32\);$')
def access_kinds(f, hwvars=None):
    """statement -> 'fast', 'checked' or 'wg' (a store to the GX write-gather pipe); hwvars: collects globals that get a hardware address"""
    B = f.blocks; n = len(B); IN_ = [None] * n; out = {}
    if not B: return out
    def step(i, v, rec):
        s = f.st[i]
        if f.kind[i] in (CALLK, IC):
            for k in [k for k in v if k == 'ea' or k < 14]: del v[k]
            return
        if hwvars is not None:
            m = STG.match(s)
            if m and is_hw(v.get(int(m.group(2)))): hwvars.add(int(m.group(1)))
        for m in re.finditer(r'%s|%s' % (ASSIGN.pattern, MEMOP.pattern), s):
            if m.group(3):                                                   # an assignment
                for q in MEMOP.finditer(m.group(4)): use(i, s, m.start(4) + q.end(), q, v, rec)
                k = 'ea' if m.group(2) else int(m.group(1))
                x = ev(m.group(4), v) if m.group(3) == '=' else (v.get(k) if m.group(4).startswith('ctx.cr') else 'T' if v.get(k) is not None else None)
                if x is None or k in (1, 2, 13): v.pop(k, None)
                else: v[k] = x
            else: use(i, s, m.end(), m, v, rec)
    def use(i, s, at, m, v, rec):
        if not rec: return
        a = ea_split(s, at); q = m.group(0)
        if 'psq' in q: a = 'ea'
        if re.fullmatch(r'ea \+ \d+', a): a = 'ea'
        x = ev(a, v)
        k = 'fast'
        if x == 'T' or isinstance(x, int) and not (0x80000000 <= x < 0x84000000): k = 'checked'
        if x == WGPIPE and ('STORE' in q or 'store_u' in q or 'psq_store' in q): k = 'wg'
        if out.get(i, k) != k: k = 'checked'
        out[i] = k
    work = [0]; IN_[0] = {}
    for rec in (False, True):
        if rec: work = [j for j in range(n) if IN_[j] is not None]
        while work:
            j = work.pop(); v = dict(IN_[j])
            for i in range(B[j][0], B[j][1]): step(i, v, rec)
            if rec: continue
            for s in B[j][2]:
                if s < 0: continue
                o = IN_[s]
                if o is None: IN_[s] = dict(v); work.append(s); continue
                w = dict(o)                                                  # join: equal constants stay, anything hardware stays 'T'
                for k in set(o) | set(v):
                    a, b = o.get(k), v.get(k)
                    if a == b: continue
                    hw = any(x == 'T' or isinstance(x, int) and HWLO <= x < HWHI for x in (a, b))
                    if hw: w[k] = 'T'
                    else: w.pop(k, None)
                if w != o: IN_[s] = w; work.append(s)
    return out
LFS = re.compile(r'wii_ps_fill\(&ctx\.f(\d+), wii_bits_f64\(wii_single_to_double_bits(?:_hot)?\(wii_load_u32(?:_hot)?\(ea\)\)\)\);')
PSQL = re.compile(r'wii_psq_load(?:_inl)?\(&ctx\.f(\d+), ea, ([01]), ctx\.gqr\[0\]\);')
PSQS = re.compile(r'wii_psq_store(?:_inl)?\(&ctx\.f(\d+), ea, ([01]), ctx\.gqr\[0\]\);')
STFS = re.compile(r'float\(ctx\.f(\d+)\.f64\)')
STFX = re.compile(r'wii_f32_bits\(\(float\)ctx\.f(\d+)\.ps0\)')
FMR = re.compile(r'^ctx\.f(\d+)\.f64 = ctx\.f(\d+)\.f64;$')
CAST = {'2': 'u8', '3': 'u16', '4': 's8', '5': 's16'}      # what the SDK keeps in GQR2..5 (wii_fast.h WII_FAST_CAST; tested at run time)
def raw_sets(f, clob):
    """statement -> FPR halves whose local still holds exactly the 32 bits a float load brought (wN / vN keep them)"""
    B = f.blocks; n = len(B); IN_ = [None] * n; at = {}
    def step(i, v):
        s = f.st[i]
        if f.kind[i] in (CALLK, IC): return v & ~clob(i)
        u, d = use_def(s)
        fp = d & (rng(F0, 0, 31) | rng(F1, 0, 31))
        if not fp: return v
        m = FMR.match(s)
        if m: a, b = int(m.group(1)), int(m.group(2)); return v & ~F0(a) | (F0(a) if v & F0(b) else 0)
        v &= ~fp
        m = LFS.search(s)
        if m: v |= F0(int(m.group(1))) | F1(int(m.group(1)))
        m = PSQL.search(s)
        if m: v |= F0(int(m.group(1))) | (F1(int(m.group(1))) if m.group(2) == '0' else 0)
        return v
    if not B: return at
    IN_[0] = 0; work = [0]
    while work:
        j = work.pop(); v = IN_[j]
        for i in range(B[j][0], B[j][1]): v = step(i, v)
        for s in B[j][2]:
            if s < 0: continue
            w = v if IN_[s] is None else IN_[s] & v
            if w != IN_[s]: IN_[s] = w; work.append(s)
    for j in range(n):
        if IN_[j] is None: continue
        v = IN_[j]
        for i in range(B[j][0], B[j][1]): at[i] = v; v = step(i, v)
    return at
def fast(s, kind, raw):
    """guest memory forms of one statement (still with ctx registers) -> wii_fast.h forms; returns the text, raw halves used / set"""
    used = made = 0
    m = LFS.search(s)
    if m and kind == 'fast':
        n = int(m.group(1)); made = F0(n) | F1(n)
        s = s[:m.start()] + f'w{n} = v{n} = wii_f_ld32(ea); wii_ps_fill(&ctx.f{n}, wii_f_s2d(w{n}));' + s[m.end():]
    m = PSQL.search(s)
    if m and kind == 'fast':
        n = int(m.group(1)); made = F0(n) | F1(n)
        s = s[:m.start()] + (f'w{n} = wii_f_ld32(ea); ctx.f{n}.ps0 = wii_f_s2d(w{n}); ' + (f'v{n} = wii_f_ld32(ea + 4); ctx.f{n}.ps1 = wii_f_s2d(v{n});'
            if m.group(2) == '0' else f'v{n} = 0x3F800000u; ctx.f{n}.ps1 = 1.0;')) + s[m.end():]
    m = PSQS.search(s)
    if m and kind == 'fast':
        n = int(m.group(1)); a = f'wii_f_d2s(ctx.f{n}.ps0)'; b = f'wii_f_d2s(ctx.f{n}.ps1)'
        if raw & F0(n): a = f'w{n}'; used |= F0(n)
        if raw & F1(n) and m.group(2) == '0': b = f'v{n}'; used |= F1(n)
        s = s[:m.start()] + f'wii_f_st32(ea, {a});' + (f' wii_f_st32(ea + 4, {b});' if m.group(2) == '0' else '') + s[m.end():]
    if m and kind == 'wg':                                                    # a matrix row into the GX pipe
        n = int(m.group(1)); a = f'wii_f_d2s(ctx.f{n}.ps0)'; b = f'wii_f_d2s(ctx.f{n}.ps1)'
        if raw & F0(n): a = f'w{n}'; used |= F0(n)
        if raw & F1(n) and m.group(2) == '0': b = f'v{n}'; used |= F1(n)
        s = s[:m.start()] + f'(void)ea; wii_wg_st32({a});' + (f' wii_wg_st32({b});' if m.group(2) == '0' else '') + s[m.end():]
    m = STFS.search(s)
    if m and raw & F0(int(m.group(1))) and s.startswith('temp.f32 = '): n = int(m.group(1)); s = f'temp.u32 = w{n};'; used |= F0(n)
    m = STFX.search(s)
    if m and raw & F0(int(m.group(1))): n = int(m.group(1)); s = s.replace(m.group(0), f'w{n}'); used |= F0(n)
    m = FMR.match(s)
    if m and raw & F0(int(m.group(2))): a, b = m.group(1), m.group(2); s += f' w{a} = w{b};'; made |= F0(int(a)) | F0(int(b))
    if kind == 'fast':
        s = re.sub(r'wii_psq_load(?:_inl)?\(&ctx\.f(\d+), ea, 1, (ctx\.gqr\[([2-5])\])\);', lambda m: f'ctx.f{m.group(1)}.ps0 = wii_f_psq_l1_{CAST[m.group(3)]}(ea, {m.group(2)}); ctx.f{m.group(1)}.ps1 = 1.0;', s)
        s = re.sub(r'wii_psq_store(?:_inl)?\(&ctx\.f(\d+), ea, 1, (ctx\.gqr\[([2-5])\])\);', lambda m: f'wii_f_psq_s1_{CAST[m.group(3)]}(ctx.f{m.group(1)}.ps0, ea, {m.group(2)});', s)
        s = re.sub(r'wii_psq_load(?:_inl)?\(&ctx\.f(\d+), ea, 1, (ctx\.gqr\[\d\])\);', r'ctx.f\1.ps0 = wii_f_psq_l1(ea, \2); ctx.f\1.ps1 = 1.0;', s)
        s = re.sub(r'wii_psq_load(?:_inl)?\(&ctx\.f(\d+), ea, 0, (ctx\.gqr\[\d\])\);', r'ctx.f\1 = wii_f_psq_l2(ea, \2);', s)
    s = CMPF.sub(lambda m: fcmp(m.group(1), m.group(2), m.group(3)), s); s = CMPD.sub(lambda m: fcmp(m.group(2), m.group(3), m.group(1)), s)
    s = re.sub(r'wii_psq_load(?:_inl)?\(&ctx\.f(\d+), ([^;]*);', r'{ WiiPS t_; wii_psq_load_q(&t_, \2; ctx.f\1 = t_; }', s)
    s = re.sub(r'wii_psq_store(?:_inl)?\(&ctx\.f(\d+), ([^;]*);', r'{ const WiiPS t_ = ctx.f\1; wii_psq_store_q(&t_, \2; }', s)
    if kind == 'fast':
        s = re.sub(r'wii_bits_f64\(wii_single_to_double_bits(?:_hot)?\(wii_load_u32(?:_hot)?\(ea\)\)\)', 'wii_f_s2d(wii_f_ld32(ea))', s)
        s = re.sub(r'\bPPC_LOAD_U(\d+)(?:_INL)?\(', r'wii_f_ld\1(', s); s = re.sub(r'\bwii_load_u(\d+)(?:_hot)?\(', r'wii_f_ld\1(', s)
        s = re.sub(r'\bPPC_STORE_U(\d+)(?:_INL)?\(', r'wii_f_st\1(', s); s = re.sub(r'\bwii_store_u(\d+)(?:_hot)?\(', r'wii_f_st\1(', s)
    elif kind == 'wg' and 'U64' not in s and 'u64' not in s:
        s = re.sub(r'\b(?:PPC_STORE_U(\d+)(?:_INL)?|wii_store_u(\d+)(?:_hot)?)\([^,]*, ', lambda m: f'wii_wg_st{m.group(1) or m.group(2)}(', s)
    return s, used, made

def valid(f, yd):
    """call -> registers that may hold something meaningful there (not only what an earlier call left)"""
    B = f.blocks; IN_ = [None] * len(B); at = {}; work = [0] if B else []
    if B: IN_[0] = ALL
    while work:
        j = work.pop(); v = IN_[j]
        for i in range(B[j][0], B[j][1]):
            if i in f.removed: continue
            if f.kind[i] in (CALLK, IC): at[i] = v; y = yd[f.arg[i] if f.kind[i] == CALLK else None]; v = v & ~y | y & RES
            else: v |= use_def(f.st[i])[1]
        for s in B[j][2]:
            if s < 0: continue
            o = v if IN_[s] is None else v | IN_[s]
            if o != IN_[s]: IN_[s] = o; work.append(s)
    return at

def emit(f, mu, ru, md, yd, lo, sig):
    if f.opaque:
        return ['\tPPC_FUNC_PROLOGUE();'] + ['\t' + (calltext(s) if f.kind[i] in (CALLK, IC) else s) for i, s in enumerate(f.st)], 0, 0
    me = sig.get(f.name); mine = me.bits if me else 0
    keep = lo | (G(1) if not mine & G(1) else 0)      # what goes back to ctx at the end; r1 of a parameter: the caller still has it
    if me: keep &= ~(me.retbit | mine & G(1))
    back = 'return;' if not me or not me.ret else 'return r3;' if me.ret == 'r3' else 'return f1.ps0;'
    B = f.blocks; st, k = f.st, f.kind
    L = 0
    for i in range(len(st)):
        if i in f.removed: continue
        if k[i] == CALLK: continue
        u, d = use_def(st[i]); L |= u | d
    L &= ~LR
    L |= mine
    ok = valid(f, yd)
    for i, v in ok.items():
        q = sig.get(f.arg[i]) if k[i] == CALLK else None
        if q: L |= q.bits & v
    mfcr = any(MFCR1.match(s) for s in st)
    def ud(i): return ud2(f, i, ru, md, yd)
    INb, OUTb = live_local(f, ud, lo | G(1)); entry_ = low(INb[0]) if B else 0
    # dirty: the local is newer than ctx. Calls: store what is needed, then those are clean
    after = {}                                        # live after a call statement
    for j, (b, e, su) in enumerate(B):
        l = OUTb[j]
        for i in range(e - 1, b - 1, -1):
            if k[i] in (CALLK, IC) and i not in f.removed:
                after[i] = l & ALL | l >> W & RES
                q = sig.get(f.arg[i]) if k[i] == CALLK else None
                if q: L |= after[i] & q.retbit
            u, d = ud(i); l = (l & ~d) | u
    def callsets(i):
        g = f.arg[i] if k[i] == CALLK else None; q = sig.get(g)
        need = L & (mu[g] | (yd[g] & ~md[g] & after[i])) & ~(q.bits if q else 0)
        return need, L & yd[g], L & (q.retbit & after[i] | (G(1) if q.r1 else 0)) if q else 0
    def step(i, dirty):
        if i in f.removed: return dirty
        if k[i] in (CALLK, IC):
            need, clob, new = callsets(i); return dirty & ~need & ~clob | new
        return dirty | (use_def(st[i])[1] & L)
    n = len(B); Din = [mine] * n; seen = [False] * n; work = [0] if B else []
    if B: seen[0] = True
    while work:
        j = work.pop(); d = Din[j]
        for i in range(B[j][0], B[j][1]): d = step(i, d)
        for s in B[j][2]:
            if s < 0: continue
            v = Din[s] | d if seen[s] else d
            if s == 0: v |= mine
            if v != Din[s] or not seen[s]: Din[s] = v; seen[s] = True; work.append(s)
    entry = entry_ & L & ~mine
    assert f.name in _G['hooks'] or not entry & ~(f.garb | mu[f.name] | G(1) | lo & yd[f.name] & ~md[f.name] | ru[f.name] | lo & ~yd[f.name]), (f.name, names(entry & ~mu[f.name]))
    kinds = access_kinds(f) if FAST and f.name not in CHECKED else {}
    raws = raw_sets(f, lambda i: yd[f.arg[i] if k[i] == CALLK else None]) if FAST else {}
    text = {}; usedw = madew = 0
    if FAST:
        for i in range(len(st)):
            if i in f.removed or k[i] in (CALLK, IC): continue
            s, a, b = fast(st[i], kinds.get(i), raws.get(i, 0))
            text[i] = s; usedw |= a; madew |= b
    wgg = wg_groups(f, text, kinds) if FAST else {}; wgn = [0, 0, 0]      # last statement, bytes, offset of the open group
    def rw(i):
        s = rewrite(text.get(i, st[i]))
        if i in wgg: wgn[:] = [wgg[i][0], wgg[i][1], 0]
        if wgn[1]:
            def one(m): o = wgn[2]; wgn[2] += int(m.group(1)) // 8; return f'wii_wgb_st{m.group(1)}(g_ + {o}, '
            s = WGST.sub(one, s)
            if i in wgg: s = f'{{ uint8_t t_g[{wgn[1]}]; uint8_t* const g_ = wii_wgb_begin({wgn[1]}, t_g);\n\t' + s
            if i == wgn[0]:
                assert wgn[2] == wgn[1], (f.name, i, wgn)
                s += f'\n\twii_wgb_end(g_, {wgn[1]}, t_g); }}'; wgn[1] = 0
        return s
    o = ['\tPPC_FUNC_PROLOGUE();']
    g = [i for i in range(32) if L & G(i)]
    for i in g:
        if mine & G(i): continue
        o.append(f'\tuint32_t r{i} = ctx.r{i}.u32;' if entry & G(i) else f'\tuint32_t r{i}{" = 0xDEAD0000u" if POISON else ""};')
    fp = [i for i in range(32) if L & (F0(i) | F1(i))]
    if fp: o.append('\tWiiPS ' + ', '.join(f'f{i}' for i in fp) + ';')
    w = [f'w{i}' for i in range(32) if (usedw | madew) & F0(i)] + [f'v{i}' for i in range(32) if (usedw | madew) & F1(i)]
    if w: o.append('\tuint32_t ' + ', '.join(w) + ';')
    cr = [i for i in range(8) if L & CRall(i) or mfcr]
    if cr: o.append('\tPPCCRRegister ' + ', '.join(f'cr{i}' + ('{}' if mfcr else '') for i in cr) + ';')
    if L & CA: o.append('\tuint8_t ca;')
    if L & CTR: o.append('\tuint32_t ctr;')
    if POISON:
        for i in fp: o.append(f'\tf{i}.ps0 = f{i}.ps1 = -12345.678;')
        for i in cr: o.append(f'\tcr{i}.lt = cr{i}.gt = cr{i}.eq = cr{i}.so = 1;')
    if me: o += [f'\tf{i}.ps0 = p{i};' for i in me.fp]
    o += ['\t' + x for x in moves(entry & ~rng(G, 0, 31), False)]
    nst = nld = 0
    for j, (b, e, su) in enumerate(B):
        d = Din[j]
        for i in range(b, e):
            s = st[i]
            if i in f.removed: continue
            if not seen[j] and k[i] not in (LABEL, CLOSE, IFB, SWITCH, CASE): # unreachable: keep the structure only
                if k[i] not in (GOTO, RET, TRAP): continue
            if k[i] in (CALLK, IC):
                need, clob, new = callsets(i); q = sig.get(f.arg[i]) if k[i] == CALLK else None
                sv = moves(need & d, True); rl = moves(clob & after[i] & ~(q.retbit if q else 0), False); nst += len(sv); nld += len(rl)
                if q:
                    v = ok.get(i, ALL)
                    t = q.call(f.arg[i], [f'r{x}' if v & G(x) else '0' for x in q.g] + [f'f{x}.ps0' if v & F0(x) else '0.0' for x in q.fp]) + ';'
                    if q.retbit & after[i]: t = ('r3 = ' if q.ret == 'r3' else 'f1.ps0 = ') + t
                else: t = calltext(rewrite(s))
                o += ['\t' + x for x in sv]; o.append('\t' + t); o += ['\t' + x for x in rl]
                d = d & ~need & ~clob | new; continue
            if k[i] in (RET, IFR):
                w = moves(d & L & keep, True); nst += len(w)
                if k[i] == IFR and w: o.append('\t' + rw(i)[:-len('return;')] + '{ ' + ' '.join(w) + f' {back} }}')
                elif k[i] == IFR: o.append('\t' + rw(i)[:-len('return;')] + back)
                else: o += ['\t' + x for x in w]; o.append('\t' + back)
                continue
            if SETLR.match(s) and not KEEP_LR: continue
            o.append(('' if k[i] == LABEL else '\t') + (s if k[i] == LABEL else rw(i)))
            d = step(i, d)
        if k[e - 1] not in (RET, GOTO, TRAP) and e == len(st):      # falls off the end = return
            w = moves(d & L & keep, True); nst += len(w); o += ['\t' + x for x in w]
            if back != 'return;': o.append('\t' + back)
    return o, nst, nld

CMPF = re.compile(r'\{ uint32_t c = wii_ps_cmp\(([^,;]+), ([^,;]+)\); ctx\.cr(\d)\.lt = \(c >> 3\) & 1; ctx\.cr\3\.gt = \(c >> 2\) & 1; ctx\.cr\3\.eq = \(c >> 1\) & 1; ctx\.cr\3\.so = c & 1; \}')
CMPD = re.compile(r'^ctx\.cr(\d)\.compare\((ctx\.f\d+\.\w+), (ctx\.f\d+\.\w+)\);$')
def fcmp(a, b, n):
    """every flag by itself: the C++ compiler drops the ones nobody reads and makes one vcmp + branch of the rest"""
    return f'{{ const double a_ = {a}, b_ = {b}; ctx.cr{n}.lt = a_ < b_; ctx.cr{n}.gt = a_ > b_; ctx.cr{n}.eq = a_ == b_; ctx.cr{n}.so = __builtin_isunordered(a_, b_); }}'

# ---- groups of stores to the GX pipe (wii_fast.h wii_wgb_*) ----
WGST = re.compile(r'\bwii_wg_st(8|16|32)\(')
CALLED = re.compile(r'\b([A-Za-z_]\w*)\(')
PLAIN = re.compile(r'wii_f_\w+|wii_ps_\w+|wii_wg_st\d+|wii_force_single|wii_bits_f\d+|wii_f\d+_bits|__builtin_\w+|u?int\d+_t|float|double|compare|fabs|fabsf|if')
def wg_groups(f, text, kinds):
    """first statement -> (last statement, bytes): two or more pipe stores in one block with only register work and plain RAM accesses between"""
    out = {}
    for b, e, _ in f.blocks:
        cur = None
        def close():
            if cur and cur[3] > 1: out[cur[0]] = (cur[1], cur[2])
        for i in range(b, e):
            if i in f.removed: continue
            s = text.get(i, f.st[i])
            if f.kind[i] != S or kinds.get(i) == 'checked' or any(not PLAIN.fullmatch(x) for x in CALLED.findall(s)): close(); cur = None; continue
            c = [int(x) // 8 for x in WGST.findall(s)]
            if not c: continue
            if cur and cur[2] + sum(c) > 64: close(); cur = None
            if cur: cur[1] = i; cur[2] += sum(c); cur[3] += len(c)
            else: cur = [i, i, sum(c), len(c)]
        close()
    return out

def fix_unset(f):
    """UNSET: after the last save of the entry block, give the registers their fixed value"""
    end = f.blocks[0][1]; at = -1
    for i in range(end if f.kind[end - 1] == S else end - 1):
        if any((m := x.match(f.st[i])) and int(m.group(2)) >= 14 for x in (SAVE_G, SAVE_F, SAVE_P)) or f.kind[i] == CALLK and HELPER.get(f.arg[i], 'x')[0] == 's': at = i
    assert at >= 0, ('no saves in the entry block', f.name)
    new = []
    for r in UNSET[f.name].split():
        n = int(r[1:]); new.append(f'ctx.r{n}.s64 = {UNSET_VALUE};' if r[0] == 'r' else f'wii_ps_fill(&ctx.f{n}, {float(UNSET_VALUE)});')
    # the list is exactly what is read at entry once the saves and restores are left out
    saved = {(m.group(2), m.group(1)) for i in range(at + 1) for x in (SAVE_G, SAVE_F, SAVE_P) if (m := x.match(f.st[i]))}
    def ud(i):
        s = f.st[i]
        if f.kind[i] == CALLK: return 0, 0
        for x, g, o in ((SAVE_G, 2, 1), (REST_G, 1, 2), (SAVE_F, 2, 1), (REST_F, 1, 2), (SAVE_P, 2, 1), (REST_P, 2, 1)):
            m = x.match(s)
            if m and (x in (SAVE_G, SAVE_F, SAVE_P) and i <= at or (m.group(g), m.group(o)) in saved): return 0, 0
        return use_def(s)
    want = 0
    for r in UNSET[f.name].split(): want |= G(int(r[1:])) if r[0] == 'r' else F0(int(r[1:]))
    got = live_local(f, ud, 0)[0][0] & (rng(G, 14, 31) | rng(F0, 14, 31))
    assert got == want, (f.name, 'reads at entry', names(got), 'listed', names(want))
    f.st[at + 1:at + 1] = new; f.kind[at + 1:at + 1] = [S] * len(new); f.arg[at + 1:at + 1] = [None] * len(new)
    build_blocks(f)

# ---- main ----
_G = {}
def _parse(p):
    items = parse_file(p)
    for f in items:
        if isinstance(f, Fn): build_blocks(f)
    return p, items
def _hwvars(p):
    h = set()
    for f in _G['files'][p]:
        if isinstance(f, Fn) and any(STG.match(s) for s in f.st): access_kinds(f, h)
    return h
def _strip(p):
    for f in _G['files'][p]:
        if isinstance(f, Fn) and not f.opaque: strip_saves(f)
    return p, [(f.name, f.removed, f.garb) for f in _G['files'][p] if isinstance(f, Fn) and f.removed]
RECOMP = '#define WII_RECOMPILED 1\n#include "wii_ctxreg.h"\n#include "ppc_fast.h"\n'
def _emit(p):
    mu, ru, md, yd, lo, sig = _G['sum']; out = []; a = b = 0
    for x in _G['files'][p]:
        if not isinstance(x, Fn): out.append(x); continue
        t, s, l = emit(x, mu, ru, md, yd, lo[x.name], sig); a += s; b += l
        q = sig.get(x.name)
        out.append((q.decl(x.name) if q else f'PPC_FUNC_IMPL(__imp__{x.name})') + ' {\n' + '\n'.join(t) + '\n}\n')
        if q:                                                 # the same for callers that have everything in ctx
            c = q.call(x.name, [f'ctx.r{i}.u32' for i in q.g] + [f'ctx.f{i}.ps0' for i in q.fp]) + ';'
            if q.ret: c = ('ctx.r3.u32 = ' if q.ret == 'r3' else 'ctx.f1.ps0 = ') + c
            if q.r1 and q.bits & G(1): c = f'const uint32_t r1 = ctx.r1.u32; {c.replace("ctx.r1.u32", "r1")} ctx.r1.u32 = r1;'
            out.append(f'WII_CTX_ENTRY({x.name}) {{ {c} }}\n')
    q = os.path.join(OUT, os.path.basename(p)); text = ''.join(out)
    if FAST: text = text.replace('#include "ppc_recomp_shared.h"\n', '#include "ppc_recomp_shared.h"\n#include "wii_fast.h"\n' + RECOMP, 1)
    else: text = text.replace('#include "ppc_recomp_shared.h"\n', '#include "ppc_recomp_shared.h"\n' + RECOMP, 1)
    c = 0
    if HINTS: text, c, _ = branch_hints.with_hints(text, HINTS)
    if not os.path.exists(q) or open(q).read() != text: open(q, 'w').write(text)
    return a, b, c

Fn.__slots__ += ()
class _F(Fn): __slots__ = ('opaque_saved',)
Fn = _F

def write(q, t):
    if not os.path.exists(q) or open(q).read() != t: open(q, 'w').write(t)

def ctx_header(t):
    """ppc_context.h of the optimized code: with WII_CTX_REG a function has no parameters for ctx and base (wii_ctxreg.h)"""
    for a, b in (('#define PPC_FUNC(x) void x(PPCContext& __restrict ctx, uint8_t* base)\n', '#define PPC_FUNC(x) void x()\n'),
                 ('#if defined(__clang__) // WII-PATCH\n#define PPC_FUNC_PROLOGUE() __builtin_assume(((size_t)base & 0x1F) == 0)\n#else\n#define PPC_FUNC_PROLOGUE() ((void)base)\n#endif\n', '#define PPC_FUNC_PROLOGUE() ((void)0)\n'),
                 ('typedef void PPCFunc(struct PPCContext& __restrict__ ctx, uint8_t* base);\n', 'typedef void PPCFunc();\n')):
        assert t.count(a) == 1, ('ppc_context.h', a)
        t = t.replace(a, f'#ifdef WII_CTX_REG\n{b}#else\n{a}#endif\n')
    return t

def main():
    global HELPER
    if os.path.exists('fast_checked.txt'):
        for l in open('fast_checked.txt'):
            l = l.split('#')[0].strip()
            if l: CHECKED.add(l)
    files = sorted(glob.glob(os.path.join(IN, 'ppc_recomp.*.cpp')))
    os.makedirs(OUT, exist_ok=True)
    pool = mp.get_context('fork')
    with pool.Pool() as P: parsed = dict(P.map(_parse, files, chunksize=4))
    fns = {f.name: f for p in files for f in parsed[p] if isinstance(f, Fn)}
    for f in fns.values(): f.opaque_saved = 0
    HELPER = find_helpers(fns)
    for n in () if MOCK else UNSET: fix_unset(fns[n])
    hooks = set()
    for src in (MOCK or 'nsmbw_hle.cpp',):
        if os.path.exists(src):
            for m in re.finditer(r'^(WII_HOOK|IOS_HOOK|WPAD_TODO)\(([0-9A-F]{8}),', open(src).read(), re.M): hooks.add('sub_' + m.group(2))
    hooks &= set(fns)
    force = re.compile(FORCE_OPAQUE) if FORCE_OPAQUE else None
    for f in fns.values():
        t = f.st
        if any('WiiIdleHook' in s for s in t): f.opaque, f.why = True, 'idle hook'
        elif any(use_def_raw(s)[1] & CONST for s in t): f.opaque, f.why = True, 'writes r2/r13'
        elif r1_odd(f): f.opaque, f.why = True, 'sets r1 its own way'
        elif f.name in HELPER: f.opaque, f.why = True, 'save helper'
        elif force and force.search(f.name): f.opaque, f.why = True, 'forced'
    _G['files'] = parsed; _G['hooks'] = hooks
    if FAST:
        lc = {f.name for f in fns.values() if f.why == 'lc'}
        assert MOCK or lc == LC_FNS, ('locked cache constant: expected in all of', LC_FNS, 'found in', lc)
        while True:                                   # a global can get its address from another such global
            with pool.Pool() as P: h = set().union(*P.map(_hwvars, files, chunksize=4))
            if h <= HWVARS: break
            HWVARS.update(h)
        print(f'globals with a hardware address: r13 {" ".join(map(str, sorted(HWVARS)))}')
    with pool.Pool() as P:
        for p, l in P.map(_strip, files, chunksize=4):
            for n, r, g in l: fns[n].removed = r; fns[n].garb = g
    # opaque functions still save and restore: what they restore is not changed for the caller
    for f in fns.values():
        if f.opaque and f.name not in HELPER:
            g = Fn(); g.name, g.st, g.kind, g.arg, g.blocks, g.removed = f.name, f.st, f.kind, f.arg, f.blocks, set()
            strip_saves(g)
            for i in g.removed:
                for m in (SAVE_G.match(g.st[i]), SAVE_F.match(g.st[i]), SAVE_P.match(g.st[i])): pass
            f.removed = g.removed                     # for the analysis only, the text keeps them (emit: opaque)
    # Functions that themselves read or change callee-saved registers without a save/restore this tool can match (stmw/lmw,
    # dynamic frames, assembly). They stay in ctx code: they save and restore whatever ctx holds there, which is what their
    # callers' ctx had before, so the callers see no change. The list is in --stats ("root") and was read by hand.
    roots = {}
    for f in fns.values():
        if f.name in HELPER or f.name in hooks: continue
        def own(i):
            if i in f.removed: return 0, 0
            if f.kind[i] == CALLK:
                h = HELPER.get(f.arg[i]); return (0, 0) if not h else ((h[1], 0) if h[0] == 's' else (0, h[1]))
            return use_def(f.st[i])
        rd = live_local(f, own, 0)[0][0] & SAVED & ~f.garb if f.blocks else 0
        IN_, done = flow_fwd(f, lambda i: (own(i)[1] & SAVED, 0)) if f.blocks else ([], [])
        wr = 0
        for j, (b, e, su) in enumerate(f.blocks):
            if -1 in su and done[j]:
                wr |= IN_[j]
                for i in range(b, e): wr |= own(i)[1] & SAVED
        kept = wr & ~rd if False else wr
        if rd or (kept and not only_removed(f, own)):
            roots[f.name] = (rd, kept); f.opaque, f.why = True, 'root: reads ' + names(rd) + ' / writes ' + names(kept)
    callers = {}
    for f in fns.values():
        for i, kk in enumerate(f.kind):
            if kk == CALLK and i not in f.removed: callers.setdefault(f.arg[i], set()).add(f.name)
            elif kk == IC: callers.setdefault(None, set()).add(f.name)
    # fragments and assembly that take callee-saved registers as input: their callers must pass them in ctx
    for n, (rd, wr) in list(roots.items()):
        tr = true_reads(fns[n], rd)
        if not tr: continue
        for c in callers.get(n, ()):
            FRAG.append((n, c, names(tr)))
            if not fns[c].opaque: fns[c].opaque, fns[c].why = True, f'calls the fragment {n}'
    if FRAMES: frames(fns, hooks, callers)
    mu, tu, ru, md, yd, rounds = summarize(fns, hooks, callers)
    extra = 0
    for n in fns:
        if n not in HELPER: extra |= mu[n] & ~ABI_ARGS
    print(f'{len(fns)} functions, {len(hooks)} hooked, {len(HELPER)} save helpers, {sum(f.opaque for f in fns.values())} opaque, analysis {rounds} steps')
    # live after calls
    live_after = {n: LRET for n in fns}; live_after[None] = LRET
    def follow(work):
        inw = set(work)
        while work:
            n = work.pop(); inw.discard(n); f = fns[n]
            _, OUTb = live_local(f, lambda i: ud2(f, i, ru, md, yd), live_after[n])
            for j, (b, e, su) in enumerate(f.blocks):
                l = OUTb[j]
                for i in range(e - 1, b - 1, -1):
                    if f.kind[i] in (CALLK, IC) and i not in f.removed:
                        g = f.arg[i] if f.kind[i] == CALLK else None
                        v = (l & ALL | l >> W & RES) & (yd[g] | G(1))
                        if g is None: v &= LRET               # LEFT
                        if v & ~live_after[g]:
                            live_after[g] |= v
                            if g is not None and g not in inw: inw.add(g); work.append(g)
                    u, d = ud2(f, i, ru, md, yd); l = (l & ~d) | u
    follow([n for n in fns])
    while True:                                       # any function can be the target of a call through a pointer
        odd = live_after[None]; w = [n for n in fns if odd & ~live_after[n]]
        if not w: break
        for n in w: live_after[n] |= odd
        follow(w)
    left = set()
    for n, f in fns.items():
        _, OUTb = live_local(f, lambda i: ud2(f, i, ru, md, yd), 0)
        for j, (b, e, su) in enumerate(f.blocks):
            l = OUTb[j]
            for i in range(e - 1, b - 1, -1):
                if f.kind[i] == IC and (l & ALL | l >> W & RES) & ABI_DEF & ~LRET & ~CRf(1, 2): left.add(n)
                u, d = ud2(f, i, ru, md, yd); l = (l & ~d) | u
    assert MOCK or left == LEFT, ('read after an indirect call: listed', sorted(LEFT), 'found', sorted(left))
    strange = sorted((n for n in fns if n not in HELPER and not fns[n].opaque and mu[n] & ~ABI_ARGS & ~LR), key=lambda n: n)
    print(f'extra registers read at entry by some function: {names(extra) or "none"} ({len(strange)} functions)')
    sig = signatures(fns, hooks, callers, tu, md, yd, live_after)
    print(f'{len(sig)} functions with parameters: {sum(len(q.g) for q in sig.values())} r, {sum(len(q.fp) for q in sig.values())} f, {sum(q.ret == "r3" for q in sig.values())} return r3, {sum(q.ret == "f1" for q in sig.values())} f1')
    _G['sum'] = (mu, ru, md, yd, live_after, sig)
    t = '/* tools/ppc_opt.py: the functions that take their arguments as parameters; the small ones also as text for the caller */\n#pragma once\n' + ''.join(sig[n].decl(n) + ';\n' for n in sorted(sig))
    if FAST:
        for n in sorted(sig):
            if not small(fns[n]): continue
            b = emit(fns[n], mu, ru, md, yd, live_after[n], sig)[0]
            t += sig[n].decl(n).replace('WII_FN(', 'WII_FN_INL(', 1) + ' {\n' + '\n'.join(b) + '\n}\n'; INL.add(n)
    write(os.path.join(OUT, 'ppc_fast.h'), branch_hints.with_hints(t, HINTS)[0] if HINTS else t)
    print(f'{len(INL)} small functions inlined')
    with pool.Pool() as P: r = P.map(_emit, files, chunksize=4)
    print(f'ctx stores {sum(a for a, _, _ in r)}, reloads {sum(b for _, b, _ in r)}, save/restore statements removed {sum(len(f.removed) for f in fns.values() if not f.opaque)}, branches with a hint {sum(c for _, _, c in r)}')
    for h in glob.glob(os.path.join(IN, '*.h')) + [os.path.join(IN, 'ppc_func_mapping.cpp')]:
        if os.path.exists(h):
            t = open(h).read()
            if os.path.basename(h) == 'ppc_context.h': t = ctx_header(t)
            write(os.path.join(OUT, os.path.basename(h)), t)
    if opt('--stats'):
        with open(opt('--stats'), 'w') as s:
            for n in sorted(fns):
                f = fns[n]
                if f.opaque: s.write(f'opaque {n}: {f.why}\n')
            for n, c, x in FRAG: s.write(f'fragment {n} reads {x}: called by {c}\n')
            for n in strange: s.write(f'entry {n}: {names(mu[n] & ~ABI_ARGS)}\n')

def use_def_raw(s):
    d = 0
    for m in re.finditer(r'ctx\.r(2|13)\.\w+ = ', s): d |= G(int(m.group(1)))
    return 0, d
if __name__ == '__main__': main()
