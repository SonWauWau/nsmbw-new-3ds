#!/usr/bin/env python3
import os, struct, subprocess, sys, tempfile, tomllib
OK = BAD = 0
def check(c, m):
    global OK, BAD
    if c: OK += 1
    else: BAD += 1; print('FAIL', m)
def u16(x): return x & 0xFFFF
cmplwi = lambda crf, ra, k: (10 << 26) | (crf << 23) | (ra << 16) | k
bc     = lambda bo, bi, pc, t: (16 << 26) | (bo << 21) | (bi << 16) | u16(t - pc)
lis    = lambda rd, v: (15 << 26) | (rd << 21) | u16(v)
addi   = lambda rd, ra, v: (14 << 26) | (rd << 21) | (ra << 16) | u16(v)
slwi   = lambda ra, rs: (21 << 26) | (rs << 21) | (ra << 16) | (2 << 11) | (29 << 1)
lwzx   = lambda rd, ra, rb: (31 << 26) | (rd << 21) | (ra << 16) | (rb << 11) | (23 << 1)
lwz    = lambda rd, ra, d: (32 << 26) | (rd << 21) | (ra << 16) | u16(d)
mtctr  = lambda rs: 0x7C0903A6 | (rs << 21)
b      = lambda pc, t: (18 << 26) | ((t - pc) & 0x03FFFFFC)
stwu   = lambda: (37 << 26) | (1 << 21) | (1 << 16) | u16(-32)
BCTR, BLR, NOP, MFLR = 0x4E800420, 0x4E800020, 0x60000000, 0x7C0802A6
def ha(v): return ((v + 0x8000) >> 16) & 0xFFFF

class Asm:
    def __init__(s, base): s.base = base; s.w = []; s.fix = []
    @property
    def pc(s): return s.base + 4 * len(s.w)
    def emit(s, x): s.w.append(x)
    def bytes(s):
        for i, f in s.fix: s.w[i] = f()
        return b''.join(x.to_bytes(4, 'big') for x in s.w)

def switch_fn(a, table, n_cases, style, crf, idx, scr, tbl, labels_out, expect):
    start = a.pc
    if style == 'A': a.emit(MFLR)
    a.emit(stwu())
    a.emit(cmplwi(crf, idx, n_cases - 1 if style == 'A' else n_cases))
    i_br = len(a.w); a.emit(0)                       # bgt / bge default, fixed below
    if style == 'A':
        a.emit(lis(tbl, ha(table))); a.emit(slwi(scr, idx)); a.emit(addi(tbl, tbl, table & 0xFFFF))
        a.emit(lwzx(scr, tbl, scr)); a.emit(mtctr(scr))
    else:
        a.emit(slwi(scr, idx)); a.emit(lis(tbl, ha(table))); a.emit(addi(tbl, tbl, table & 0xFFFF))
        a.emit(lwzx(12, scr, tbl)); a.emit(mtctr(12))
    bctr = a.pc; a.emit(BCTR)
    labels, ends = [], []
    for _ in range(n_cases):
        labels.append(a.pc); a.emit(NOP); ends.append(len(a.w)); a.emit(0)
    default = a.pc; a.emit(NOP)
    end = a.pc; a.emit(addi(1, 1, 32)); blr_at = a.pc; a.emit(BLR)
    for i in ends:
        pc = a.base + 4 * i; a.w[i] = b(pc, end)
    pc = a.base + 4 * i_br
    a.w[i_br] = bc(12, crf * 4 + 1, pc, default) if style == 'A' else bc(4, crf * 4, pc, default)
    labels_out.append((table, labels))
    expect['switch'].append((bctr, idx, labels))
    expect['func'].append((start, blr_at + 4 - start))

TEXT, DATA = 0x80004000, 0x80300000
a = Asm(TEXT)
tables = []
expect = {'switch': [], 'func': []}
switch_fn(a, 0x8030F000, 5, 'A', 0, 3, 0, 4, tables, expect)    # HA carry on the table address
switch_fn(a, 0x80300100, 3, 'B', 7, 5, 6, 7, tables, expect)
# decoys -----------------------------------------------------------------
a.emit(stwu()); a.emit(lwz(12, 3, 0)); a.emit(lwz(12, 12, 8)); a.emit(mtctr(12)); a.emit(BCTR)           # vtable tail call
a.emit(stwu()); a.emit(cmplwi(0, 3, 2)); i = len(a.w); a.emit(0); a.emit(lis(4, ha(0x80300200))); a.emit(slwi(3, 3))
a.emit(addi(4, 4, 0x200)); a.emit(lwzx(0, 4, 3)); scaled_bctr = a.pc; a.emit(mtctr(0)); a.emit(BCTR); scaled_bctr += 4
a.w[i] = bc(12, 1, a.base + 4 * i, a.pc); a.emit(BLR)   # CodeWarrior: scaled in place -> switch on 4*index
expect['switch'].append((scaled_bctr, 3, [TEXT] + [TEXT] * 3 + [TEXT] + [TEXT] * 3 + [TEXT]))
a.emit(stwu()); a.emit(lis(4, ha(0x80300200))); a.emit(slwi(0, 3)); a.emit(addi(4, 4, 0x200)); a.emit(lwzx(0, 4, 0)); a.emit(mtctr(0)); a.emit(BCTR)  # no bound
a.emit(stwu()); a.emit(cmplwi(0, 3, 2)); i = len(a.w); a.emit(0); a.emit(addi(3, 3, 1)); a.emit(lis(4, ha(0x80300200))); a.emit(slwi(0, 3))
a.emit(addi(4, 4, 0x200)); a.emit(lwzx(0, 4, 0)); a.emit(mtctr(0)); a.emit(BCTR); a.w[i] = bc(12, 1, a.base + 4 * i, a.pc); a.emit(BLR)  # index changed after check
a.emit(stwu()); a.emit(cmplwi(0, 3, 2)); i = len(a.w); a.emit(0); a.emit(lwz(4, 13, -0x100)); a.emit(slwi(0, 3))
a.emit(lwzx(0, 4, 0)); a.emit(mtctr(0)); a.emit(BCTR); a.w[i] = bc(12, 1, a.base + 4 * i, a.pc); a.emit(BLR)   # table pointer loaded from memory
# table base in a callee-saved register, set by a lone lis far before the bctr (CodeWarrior printf formatter)
far_start = a.pc
a.emit(stwu()); a.emit(lis(20, 0x8030))
a.emit(b(a.pc, TEXT) | 1)                                   # bl: r20 survives (callee-saved)
i = len(a.w); a.emit(0); a.emit(NOP)                       # b over a block: ends the short backward window
a.w[i] = b(a.base + 4 * i, a.pc)
a.emit(cmplwi(0, 3, 2)); j = len(a.w); a.emit(0)
a.emit(addi(4, 20, 0x300)); a.emit(slwi(0, 3)); a.emit(lwzx(0, 4, 0)); far_bctr = a.pc; a.emit(mtctr(0)); a.emit(BCTR); far_bctr += 4
far_labels = []
for k in range(3): far_labels.append(a.pc); a.emit(NOP); a.emit(BLR)
a.w[j] = bc(12, 1, a.base + 4 * j, far_labels[0])
tables.append((0x80300300, far_labels))
expect['func'].append((far_start, a.pc - far_start))         # whole function, up to the last label's blr
expect['switch'].append((far_bctr, 3, far_labels))
# r21 written twice by non-lis instructions: must not be trusted as a table base
a.emit(stwu()); a.emit(lis(21, 0x8030)); a.emit(addi(21, 21, 0x10)); a.emit(addi(21, 21, 0x10))
i = len(a.w); a.emit(0); a.emit(NOP); a.w[i] = b(a.base + 4 * i, a.pc)
a.emit(cmplwi(0, 3, 2)); j = len(a.w); a.emit(0)
a.emit(addi(4, 21, 0x300)); a.emit(slwi(0, 3)); a.emit(lwzx(0, 4, 0)); a.emit(mtctr(0)); a.emit(BCTR)
a.w[j] = bc(12, 1, a.base + 4 * j, a.pc); a.emit(BLR)
# leaf function: table base in a volatile register (lone lis), then `b` to the loop head (NSMBW 0x801C4250),
# after 2 zero padding words (NSMBW 0x80100BC8: the start must skip them, a module enters at 0x80100BD0)
a.emit(BLR); a.emit(0); a.emit(0); leaf_start = a.pc
a.emit(lis(5, 0x8030)); i = len(a.w); a.emit(0); a.emit(NOP); a.w[i] = b(a.base + 4 * i, a.pc)
a.emit(cmplwi(0, 3, 2)); j = len(a.w); a.emit(0)
a.emit(addi(4, 5, 0x340)); a.emit(slwi(0, 3)); a.emit(lwzx(0, 4, 0)); a.emit(mtctr(0)); leaf_bctr = a.pc; a.emit(BCTR)
leaf_labels = []
for k in range(3): leaf_labels.append(a.pc); a.emit(NOP); a.emit(BLR)
a.w[-1] = NOP; a.emit(addi(5, 0, 1)); a.emit(BLR)          # reused after the switch: must not matter
a.w[j] = bc(12, 1, a.base + 4 * j, leaf_labels[0])
tables.append((0x80300340, leaf_labels))
expect['func'].append((leaf_start, a.pc - leaf_start))
expect['switch'].append((leaf_bctr, 3, leaf_labels))
# loop with a strength-reduced index (NSMBW 0x802C2700): bound on r21, table indexed by r30 == 4*r21,
# aligned-frame prologue (clrlwi/mr/subfic/stwux) after padding. Variants that break the proof must be rejected.
rlwinm = lambda ra, rs, sh, mb, me: (21 << 26) | (rs << 21) | (ra << 16) | (sh << 11) | (mb << 6) | (me << 1)
mr     = lambda ra, rs: (31 << 26) | (rs << 21) | (ra << 16) | (rs << 11) | (444 << 1)
subfic = lambda rd, ra, v: (8 << 26) | (rd << 21) | (ra << 16) | u16(v)
stwux  = lambda: (31 << 26) | (1 << 21) | (1 << 16) | (11 << 11) | (183 << 1)
cmpwi  = lambda crf, ra, v: (11 << 26) | (crf << 23) | (ra << 16) | u16(v)
li     = lambda rd, v: addi(rd, 0, v)
def induction_fn(a, table, variant):
    rI, rS = (5, 6) if variant == 'volatile' else (21, 30)
    a.emit(BLR); a.emit(0); a.emit(0)                       # end of the previous function + padding
    start = a.pc
    a.emit(rlwinm(11, 1, 0, 27, 31)); a.emit(mr(12, 1)); a.emit(subfic(11, 11, -0x100)); a.emit(stwux()); a.emit(MFLR)
    a.emit(lis(22, 0x8030))
    i_skip = None
    if variant == 'skip_init': a.emit(cmpwi(0, 3, 0)); i_skip = len(a.w); a.emit(0)   # beq loop: jumps past the li pair
    a.emit(li(rI, 0)); a.emit(li(rS, 0))
    loop = a.pc
    a.emit(b(a.pc, TEXT) | 1)                                # bl: the loop calls out (r21/r30 survive)
    a.emit(cmplwi(0, rI, 2)); i_bgt = len(a.w); a.emit(0)
    a.emit(addi(4, 22, table & 0xFFFF)); a.emit(lwzx(4, 4, rS)); a.emit(mtctr(4)); bctr = a.pc; a.emit(BCTR)
    labels, ends = [], []
    for _ in range(3): labels.append(a.pc); a.emit(NOP); ends.append(len(a.w)); a.emit(0)
    step_i = a.pc; a.emit(addi(rI, rI, 1))
    step_s = a.pc; a.emit(addi(rS, rS, 8 if variant == 'step8' else 4))
    a.emit(cmpwi(0, rI, 3)); i_blt = len(a.w); a.emit(0)
    a.emit(lwz(10, 1, 0)); a.emit(mr(1, 10)); blr_at = a.pc; a.emit(BLR)
    for n, i in enumerate(ends):                             # 'split': one case enters between the two steps
        a.w[i] = b(a.base + 4 * i, step_s if (variant == 'split' and n == 2) else step_i)
    a.w[i_bgt] = bc(12, 1, a.base + 4 * i_bgt, step_i)
    a.w[i_blt] = bc(12, 0, a.base + 4 * i_blt, loop)
    if i_skip is not None: a.w[i_skip] = bc(12, 2, a.base + 4 * i_skip, loop)
    tables.append((table, labels))
    return start, blr_at + 4 - start, bctr, rS, labels
ind_start, ind_size, ind_bctr, ind_r, ind_labels = induction_fn(a, 0x80300400, 'ok')
expect['func'].append((ind_start, ind_size))
expect['switch'].append((ind_bctr, ind_r, [ind_labels[0]] + [ind_labels[0]] * 3 + [ind_labels[1]] + [ind_labels[0]] * 3 + [ind_labels[2]]))
for k, v in enumerate(('step8', 'split', 'skip_init', 'volatile')):
    induction_fn(a, 0x80300440 + 0x40 * k, v)
# --- shapes that stopped the game on 2026-12-23 (CIA 40, level 1-4 under water) or could have ---
# Helper: a scaled or plain table load with the base in `base` (low half at the use).
bl     = lambda pc, t: b(pc, t) | 1
bgtlr  = lambda: (19 << 26) | (12 << 21) | (1 << 16) | (16 << 1)
def pad(a):                                                # end of the previous function + zero padding to 16 bytes
    a.emit(BLR)
    while a.pc & 15: a.emit(0)
def load_tail(a, base, table, idx, scr, rx):               # addi rx,base,lo ; slwi scr,idx ; lwzx rx,rx,scr ; mtctr ; bctr
    a.emit(addi(rx, base, table & 0xFFFF)); a.emit(slwi(scr, idx)); a.emit(lwzx(rx, rx, scr)); a.emit(mtctr(rx)); a.emit(BCTR)
    return a.pc - 4
def x4(labels): return [l for k, L in enumerate(labels) for l in ([L] + ([labels[0]] * 3 if k + 1 < len(labels) else []))]
# 1. base register r16 used for something else first, then lis r16 before the loop (NSMBW sub_800ECAE0, bctr 0x800ED9F4).
#    'case_writes': a case changes r16 and loops: only visible once the labels are edges. 'two_values': two lis reach the use.
#    'volatile_call': base in r9 and a call in the loop.
def reused_fn(a, table, variant):
    base = 9 if variant == 'volatile_call' else 16
    pad(a); start = a.pc
    a.emit(stwu()); a.emit(MFLR)
    a.emit(li(base, 0)); a.emit(addi(base, base, 1))
    a.emit(cmpwi(0, 3, 0)); i_a = len(a.w); a.emit(0)      # beq over the second lis ('two_values')
    if variant == 'two_values': a.emit(lis(base, 0x8031)); i_b = len(a.w); a.emit(0)
    a.w[i_a] = bc(12, 2, a.base + 4 * i_a, a.pc)
    a.emit(lis(base, 0x8030))
    if variant == 'two_values': a.w[i_b] = b(a.base + 4 * i_b, a.pc)
    i_in = len(a.w); a.emit(0)                             # b into the loop
    loop = a.pc
    a.emit(bl(a.pc, TEXT))
    a.w[i_in] = b(a.base + 4 * i_in, a.pc)
    a.emit(cmplwi(0, 5, 2)); i_bgt = len(a.w); a.emit(0)
    a.emit(addi(6, base, table & 0xFFFF)); a.emit(slwi(5, 5)); a.emit(lwzx(6, 6, 5)); a.emit(mtctr(6)); bctr = a.pc; a.emit(BCTR)
    labels, ends = [], []
    for k in range(3):
        labels.append(a.pc); a.emit(lis(base, 0x8031) if variant == 'case_writes' and k == 1 else NOP)
        if k < 2: ends.append(len(a.w)); a.emit(0)         # the last case falls into the join
    join = a.pc
    a.emit(cmpwi(0, 3, 9)); a.emit(bc(12, 0, a.pc, loop))
    a.emit(addi(1, 1, 32)); a.emit(BLR); end = a.pc
    for i in ends: a.w[i] = b(a.base + 4 * i, join)
    a.w[i_bgt] = bc(12, 1, a.base + 4 * i_bgt, join)
    tables.append((table, labels))
    return start, end - start, bctr, labels
f_start, f_size, f_bctr, f_labels = reused_fn(a, 0x80300600, 'ok')
expect['func'].append((f_start, f_size)); expect['switch'].append((f_bctr, 5, x4(f_labels)))
reject = {v: reused_fn(a, 0x80300640 + 0x40 * k, v)[2] for k, v in enumerate(('case_writes', 'two_values', 'volatile_call'))}
#    'hidden': the table pointer overwrites the base (addi r16,r16 ; lwzx r16) and one label is the join in front of the
#    back edge. Without the labels as edges the base looks constant; with them the second round has garbage in r16.
pad(a); a.emit(stwu()); a.emit(li(16, 0)); a.emit(lis(16, 0x8030)); a.emit(b(a.pc, a.pc + 4))
loop = a.pc; a.emit(cmplwi(0, 5, 2)); i = len(a.w); a.emit(0)
a.emit(addi(16, 16, 0x7C0)); a.emit(slwi(5, 5)); a.emit(lwzx(16, 16, 5)); a.emit(mtctr(16)); reject['hidden'] = a.pc; a.emit(BCTR)
f_labels = [a.pc]; a.emit(NOP); a.emit(BLR); f_labels.append(a.pc); a.emit(NOP); a.emit(BLR); f_labels.append(a.pc)
a.w[i] = bc(12, 1, a.base + 4 * i, a.pc); a.emit(cmpwi(0, 3, 9)); a.emit(bc(12, 0, a.pc, loop)); a.emit(BLR)
tables.append((0x803007C0, f_labels))
#    'via_table': one value of the base comes only through the cases of a table that cannot be read (no bound check)
pad(a); a.emit(stwu()); a.emit(li(16, 0)); a.emit(lis(16, 0x8031)); a.emit(cmpwi(0, 3, 0)); i = len(a.w); a.emit(0)
a.emit(lis(4, 0x8030)); a.emit(slwi(0, 3)); a.emit(addi(4, 4, 0x200)); a.emit(lwzx(0, 4, 0)); a.emit(mtctr(0)); a.emit(BCTR)
a.emit(NOP); j = len(a.w); a.emit(0)                       # a case: goes to the use with 0x8031
a.w[i] = bc(12, 2, a.base + 4 * i, a.pc); a.emit(lis(16, 0x8030)); a.w[j] = b(a.base + 4 * j, a.pc); a.emit(b(a.pc, a.pc + 4)); a.w[j] = b(a.base + 4 * j, a.pc)
a.emit(cmplwi(0, 5, 2)); i = len(a.w); a.emit(0)
a.emit(addi(6, 16, 0x7E0)); a.emit(slwi(5, 5)); a.emit(lwzx(6, 6, 5)); a.emit(mtctr(6)); reject['via_table'] = a.pc; a.emit(BCTR)
f_labels = []
for k in range(3): f_labels.append(a.pc); a.emit(NOP); a.emit(BLR)
a.w[i] = bc(12, 1, a.base + 4 * i, f_labels[2]); tables.append((0x803007E0, f_labels))
# 1b. two such tables in one loop: the proof of each walks through the cases of the other
pad(a); f_start = a.pc
a.emit(stwu()); a.emit(li(16, 0)); a.emit(li(17, 0)); a.emit(lis(16, 0x8030)); a.emit(lis(17, 0x8030)); a.emit(b(a.pc, a.pc + 4))
loop = a.pc; pair = []
for base, table in ((16, 0x80300800), (17, 0x80300840)):
    a.emit(cmplwi(0, 5, 1)); i = len(a.w); a.emit(0)
    a.emit(addi(6, base, table & 0xFFFF)); a.emit(slwi(0, 5)); a.emit(lwzx(6, 6, 0)); a.emit(mtctr(6)); g_bctr = a.pc; a.emit(BCTR)
    g_labels = [a.pc]; a.emit(NOP); j = len(a.w); a.emit(0); g_labels.append(a.pc); a.emit(NOP)
    a.w[i] = bc(12, 1, a.base + 4 * i, a.pc); a.w[j] = b(a.base + 4 * j, a.pc)
    a.emit(lwz(5, 3, 4)); tables.append((table, g_labels)); pair.append((g_bctr, 5, g_labels))
a.emit(cmpwi(0, 5, 9)); a.emit(bc(12, 0, a.pc, loop)); a.emit(BLR)
expect['func'].append((f_start, a.pc - f_start)); expect['switch'] += pair
# 2. bgtlr as the bound check (NSMBW 0x80213240)
pad(a); f_start = a.pc
a.emit(lwz(0, 3, 4)); a.emit(cmplwi(0, 0, 2)); a.emit(bgtlr()); a.emit(lis(6, 0x8030)); a.emit(slwi(0, 0)); a.emit(addi(6, 6, 0x700))
a.emit(lwzx(6, 6, 0)); a.emit(mtctr(6)); f_bctr = a.pc; a.emit(BCTR)
f_labels = []
for k in range(3): f_labels.append(a.pc); a.emit(NOP); a.emit(BLR)
tables.append((0x80300700, f_labels)); expect['func'].append((f_start, a.pc - f_start)); expect['switch'].append((f_bctr, 0, x4(f_labels)))
# 3. the lis stands before the loop, the bound check inside it (NSMBW DVDCancel, bctr 0x801CF458)
pad(a); f_start = a.pc
a.emit(stwu()); a.emit(lis(31, 0x8030)); loop = a.pc
a.emit(lwz(3, 29, 8)); a.emit(addi(0, 3, -4)); a.emit(cmplwi(0, 0, 2)); i = len(a.w); a.emit(0)
a.emit(addi(3, 31, 0x740)); a.emit(slwi(0, 0)); a.emit(lwzx(3, 3, 0)); a.emit(mtctr(3)); f_bctr = a.pc; a.emit(BCTR)
f_labels = [a.pc]; a.emit(NOP); f_labels.append(a.pc); a.emit(bl(a.pc, TEXT)); a.emit(b(a.pc, loop)); f_labels.append(a.pc); a.emit(NOP); a.emit(BLR)
a.w[i] = bc(12, 1, a.base + 4 * i, f_labels[1])
tables.append((0x80300740, f_labels)); expect['func'].append((f_start, a.pc - f_start)); expect['switch'].append((f_bctr, 0, x4(f_labels)))
# 4. leaf function with early blr and two tables, the second one behind a loop back edge, its base set before the loop
#    (NSMBW 0x802237F0): one function from its real start, not one per blr
#    (the block behind the second blr is reached by `b` only, like the start of a function by a tail call).
pad(a); f_start = a.pc
a.emit(cmplwi(0, 0, 6)); i = len(a.w); a.emit(0); a.emit(li(3, 0)); a.emit(BLR); a.w[i] = bc(12, 2, a.base + 4 * i, a.pc)
a.emit(cmplwi(0, 6, 1)); i_def = len(a.w); a.emit(0)
a.emit(lis(3, 0x8030)); a.emit(slwi(0, 6)); a.emit(addi(3, 3, 0x780)); a.emit(lwzx(3, 3, 0)); a.emit(mtctr(3)); f_bctr = a.pc; a.emit(BCTR)
f_labels = [a.pc]; a.emit(li(0, 2)); i_j0 = len(a.w); a.emit(0); f_labels.append(a.pc); a.emit(li(0, 4)); i_j1 = len(a.w); a.emit(0)
a.w[i_def] = bc(12, 1, a.base + 4 * i_def, a.pc); a.emit(li(3, 0)); a.emit(BLR)
for i in (i_j0, i_j1): a.w[i] = b(a.base + 4 * i, a.pc)
a.emit(lis(4, 0x8030)); i_t = len(a.w); a.emit(0); loop = a.pc
a.emit(lwz(9, 8, 0)); a.emit(cmplwi(0, 9, 7)); a.emit(bc(12, 2, a.pc, a.pc + 12)); a.emit(li(3, 0)); a.emit(BLR)      # early blr in the loop
a.emit(cmplwi(0, 9, 1)); i_def = len(a.w); a.emit(0)
a.emit(addi(7, 4, 0x790)); a.emit(slwi(6, 9)); a.emit(lwzx(7, 7, 6)); a.emit(mtctr(7)); g_bctr = a.pc; a.emit(BCTR)
g_labels = [a.pc]; a.emit(li(6, 2)); i_k = len(a.w); a.emit(0); g_labels.append(a.pc); a.emit(li(6, 4))
a.w[i_k] = b(a.base + 4 * i_k, a.pc); a.w[i_t] = b(a.base + 4 * i_t, a.pc); a.w[i_def] = bc(12, 1, a.base + 4 * i_def, a.pc)
a.emit(cmpwi(0, 8, 0)); a.emit(bc(12, 0, a.pc, loop)); a.emit(BLR)
tables += [(0x80300780, f_labels), (0x80300790, g_labels)]
expect['func'].append((f_start, a.pc - f_start)); expect['switch'] += [(f_bctr, 6, f_labels), (g_bctr, 9, g_labels)]
# save/restore helpers ----------------------------------------------------
savres = {}
for op, first, step, name in ((36, -0x48, 4, '_savegpr_'), (32, -0x48, 4, '_restgpr_'), (54, -0x90, 8, '_savefpr_'), (50, -0x90, 8, '_restfpr_')):
    savres[name] = a.pc
    for n in range(18): a.emit((op << 26) | ((14 + n) << 21) | (11 << 16) | u16(first + step * n))
    a.emit(BLR)
for n in range(17): a.emit((36 << 26) | ((14 + n) << 21) | (11 << 16) | u16(-0x48 + 4 * n))           # incomplete: must not match
a.emit(BLR)
# entry point shaped like CodeWarrior's __start: forward branches past unconditional b's, ends with b exit
def b_(at, target, link=0): return (18 << 26) | ((target - at) & 0x03FFFFFC) | link
start_at = a.pc
a.emit(b_(a.pc, TEXT, 1))                                  # bl __init_registers
a.emit(cmplwi(0, 3, 0)); i1 = len(a.w); a.emit(0)          # beq L1
i2 = len(a.w); a.emit(0)                                   # b L2 (inside: L1 is still ahead)
L1 = a.pc; a.w[i1] = bc(12, 2, a.base + 4 * i1, L1)
a.emit(addi(3, 3, 1)); i3 = len(a.w); a.emit(0)            # bne L3
i4 = len(a.w); a.emit(0)                                   # b L2
L2 = a.pc; a.emit(0x60000000)
L3 = a.pc; a.w[i3] = bc(4, 2, a.base + 4 * i3, L3); a.emit(0x60000000)
a.w[i2] = b_(a.base + 4 * i2, L2); a.w[i4] = b_(a.base + 4 * i4, L2)
end_b = a.pc; a.emit(b_(a.pc, TEXT))                       # b exit (far): end of __start
a.emit(0)                                                  # padding must not be included
start_size = end_b + 4 - start_at
text = a.bytes()

data = bytearray(0x10000)
for table, labels in tables:
    for k, l in enumerate(labels): o = table - DATA + 4 * k; data[o:o + 4] = l.to_bytes(4, 'big')
data[0x200:0x20C] = b''.join(x.to_bytes(4, 'big') for x in (TEXT, TEXT, TEXT))

def dol(sections, entry):
    off = [0] * 18; addr = [0] * 18; size = [0] * 18; body = b''; cur = 0x100
    for slot, (ad, blob) in sections.items(): off[slot] = cur; addr[slot] = ad; size[slot] = len(blob); body += blob; cur += len(blob)
    h = struct.pack('>18I18I18I', *off, *addr, *size) + struct.pack('>III', 0x80400000, 0x100, entry)
    return h.ljust(0x100, b'\0') + body

# a prelinked REL image with its own jump table ------------------------------
REL_LOAD, REL_CODE, REL_DATA = 0x80800000, 0x80800100, 0x80800800
r = Asm(REL_CODE)
rtables = []
switch_fn(r, REL_DATA + 0x10, 4, 'A', 1, 3, 0, 4, rtables, expect)
rel_img = bytearray(0x1000)
rc = r.bytes(); rel_img[0x100:0x100 + len(rc)] = rc
for table, labels in rtables:
    for k, l in enumerate(labels): o = table - REL_LOAD + 4 * k; rel_img[o:o + 4] = l.to_bytes(4, 'big')

with tempfile.TemporaryDirectory() as d:
    open(f'{d}/main.dol', 'wb').write(dol({0: (TEXT, text), 7: (DATA, bytes(data))}, start_at))
    open(f'{d}/1.linked.bin', 'wb').write(rel_img)
    open(f'{d}/modules.toml', 'w').write(f'''# generated by rel_prelink

[[module]]
id = 1
image = "1.linked.bin"
load_address = 0x{REL_LOAD:08X}
[[module.section]]
index = 1
address = 0x{REL_CODE:08X}
size = 0x{len(rc):X}
kind = "code"
[[module.section]]
index = 2
address = 0x{REL_DATA:08X}
size = 0x100
kind = "data"
''')
    res = subprocess.run(['/tmp/wii_analyse', f'{d}/main.dol', '--modules', f'{d}/modules.toml', '--switch', f'{d}/sw.toml',
                          '--functions', f'{d}/fn.toml'], capture_output=True, text=True)
    print(res.stdout.strip())
    check(res.returncode == 0, 'analyse rc ' + res.stderr)
    sw = tomllib.load(open(f'{d}/sw.toml', 'rb'))          # must be valid TOML for XenonRecomp's toml++
    fn = tomllib.load(open(f'{d}/fn.toml', 'rb'))
    got = sorted((e['base'], e['r'], e['labels']) for e in sw['switch'])
    want = sorted(expect['switch'])
    check(got == want, f'switch tables\n got  {got}\n want {want}')
    check(len(got) == 14, f'the 14 real tables (DOL A, DOL B, scaled, far lis base, leaf lis base, induction index, REL, reused base, bgtlr, lis before loop, 2 in a leaf, 2 in one loop): {len(got)}')
    for v, at in reject.items(): check(at not in {g[0] for g in got}, f'base not proven must be refused: {v}')
    check('table base confirmed by data flow: 14 of 14 (4 found that way only)' in res.stdout, 'every table base confirmed by data flow')
    funcs = {(f['address'], f['size']) for f in fn['functions']}
    for name, addr in savres.items():
        for n in range(14, 32):
            check((addr + 4 * (n - 14), (32 - n) * 4 + 4) in funcs, f'{name}{n}')
    for start, size in expect['func']:
        check((start, size) in funcs, f'function guess {start:08X}+{size:X}')
    check((start_at, start_size) in funcs, f'entry point {start_at:08X}+{start_size:X}')
    check(len(funcs) == 4 * 18 + 12 + 1, f'no extra functions ({len(funcs)})')
    check('(1 indexed by a 4x induction variable)' in res.stdout, 'exactly one induction table (4 decoys rejected)')
    check('scaled in place' not in res.stdout, 'scaled tables are no longer skipped')
    for why in ('ctr not from lwzx', 'skipped 3: no cmplwi', 'not a lis/addi', 'table base not proven by data flow', 'skipped 4: table index not proven 4 * bounded register'):
        check(why in res.stdout, 'skip reason reported: ' + why)
print(f'analyse tests: {OK} passed, {BAD} failed')
sys.exit(1 if BAD else 0)
