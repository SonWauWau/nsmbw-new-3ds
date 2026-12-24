#!/usr/bin/env python3
"""Checks nsmbw_hle.cpp against the real main.dol (wauwau's own dump, not distributed; skipped if absent).
 1. Every WII_HOOK / WII_VERIFY size + FNV-1a matches the guest code (the launcher checks this too, at start).
 2. __AI_SRC_INIT (0x8019F490) is skipped by an empty hook. That is only safe while the original leaves
    nothing behind: it returns nothing, its stores go to AICR or its own stack frame, it calls only
    OSGetTime and the register save/restore helpers, and the calibration words AIInit prepares for it are
    read by nobody else. Each of those is checked on the instruction words.
What it does NOT prove: that the game behaves like on a Wii without audio."""
import os, re, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__))
DOL = os.path.join(HERE, 'main.dol')
if not os.path.exists(DOL):
    print('nsmbw hook tests: SKIPPED (no main.dol)'); sys.exit(0)
OK = BAD = 0
def check(c, m):
    global OK, BAD
    if c: OK += 1
    else: BAD += 1; print('FAIL', m)

d = open(DOL, 'rb').read()
off = struct.unpack('>18I', d[0:72]); adr = struct.unpack('>18I', d[72:144]); siz = struct.unpack('>18I', d[144:216])
def code(a, n):
    for i in range(18):
        if siz[i] and adr[i] <= a and a + n <= adr[i] + siz[i]:
            return d[off[i] + a - adr[i]:off[i] + a - adr[i] + n]
    return None
def fnv(b):
    h = 0x811C9DC5
    for x in b: h = ((h ^ x) * 0x01000193) & 0xFFFFFFFF
    return h

src = open(os.path.join(HERE, 'nsmbw_hle.cpp')).read()
# any macro used at the start of a line with a guest address first: WII_HOOK, WII_VERIFY, IOS_HOOK, WPAD_TODO
decl = re.findall(r'^[A-Z_]+\(([0-9A-F]{8}),\s*"[^"]*",\s*(0x[0-9A-Fa-f]+),\s*(0x[0-9A-Fa-f]+)u', src, re.M)
lines = re.findall(r'^[A-Z_]+\(8[0-9A-F]{7},', src, re.M)
check(lines and len(decl) == len(lines), f'every hook declaration parsed ({len(decl)} of {len(lines)})')
for a, n, h in decl:
    b = code(int(a, 16), int(n, 16))
    check(b is not None and fnv(b) == int(h, 16), f'hook {a}: size/hash do not match main.dol')

SRC_INIT, SIZE = 0x8019F490, 0x1CC
check(any(int(a, 16) == SRC_INIT and int(n, 16) == SIZE for a, n, _ in decl), '__AI_SRC_INIT is hooked')
w = struct.unpack('>%dI' % (SIZE // 4), code(SRC_INIT, SIZE))
def s16(v): return v - 0x10000 if v & 0x8000 else v
STORES = {36, 37, 38, 39, 44, 45, 47, 52, 53, 54, 55, 60, 61}     # stw..stfdu, psq_st(u)
calls, bad_stores, sda_reads = set(), [], set()
for k, x in enumerate(w):
    pc, op, rs, ra = SRC_INIT + 4 * k, x >> 26, (x >> 21) & 31, (x >> 16) & 31
    if op == 18 and x & 1:
        calls.add((pc + (((x & 0x3FFFFFC) ^ 0x2000000) - 0x2000000)) & 0xFFFFFFFF)
    if op in STORES:
        aicr = op == 36 and ra == 31 and s16(x & 0xFFFF) == 0x6C00            # stw rX, 0x6C00(r31)
        frame = (op == 37 and rs == 1 and ra == 1) or (op == 36 and ra == 1 and s16(x & 0xFFFF) == 36)
        if not (aicr or frame): bad_stores.append(f'{pc:08X}: {x:08X}')
    if op == 31 and ((x >> 1) & 0x3FF) in (151, 183, 215, 247, 407, 439, 663, 695, 727, 759, 983):
        bad_stores.append(f'{pc:08X}: indexed store {x:08X}')
    if op == 32 and ra == 13: sda_reads.add(s16(x & 0xFFFF))
r31_writes = [x for x in w if (x >> 26) == 15 and (x >> 21) & 31 == 31]
check(r31_writes == [0x3FE0CD00], f'r31 = lis 0xCD00 (AI register base): {[hex(x) for x in r31_writes]}')
check(not bad_stores, f'stores only to AICR and the own frame: {bad_stores}')
OSGETTIME, SAVEGPR_27, RESTGPR_27 = 0x801B5F80, 0x802DCD74, 0x802DCDC0
check(calls == {OSGETTIME, SAVEGPR_27, RESTGPR_27}, f'calls only OSGetTime and save/restore: {[hex(c) for c in sorted(calls)]}')
CAL = set(range(-20928, -20891, 4))
check(sda_reads == CAL, f'reads exactly the 10 calibration words: {sorted(sda_reads)}')

# no other function loads those words (any r13-relative load or address-of in all text sections)
others = []
for i in range(7):
    if not siz[i]: continue
    for k in range(siz[i] // 4):
        pc = adr[i] + 4 * k
        x = struct.unpack_from('>I', d, off[i] + 4 * k)[0]
        op, ra = x >> 26, (x >> 16) & 31
        if ra == 13 and (op == 14 or 32 <= op <= 35 or 40 <= op <= 43 or 46 <= op <= 51) and s16(x & 0xFFFF) in CAL:
            if not SRC_INIT <= pc < SRC_INIT + SIZE: others.append(f'{pc:08X}')
check(not others, f'calibration words are read nowhere else: {others}')
# __DSP_boot_task (0x801D5F70) HLE: premises
BOOT, BSIZE, ADDTASK, HANDLER = 0x801D5F70, 0x18C, 0x801D5810, 0x801D5990
def bl_callers(target):
    out = []
    for i in range(7):
        for k in range(siz[i] // 4):
            pc = adr[i] + 4 * k; x = struct.unpack_from('>I', d, off[i] + 4 * k)[0]
            if x >> 26 == 18 and x & 1 and (pc + (((x & 0x3FFFFFC) ^ 0x2000000) - 0x2000000)) & 0xFFFFFFFF == target:
                out.append(pc)
    return out
check([ADDTASK <= c < ADDTASK + 0x60 for c in bl_callers(BOOT)] == [True], '__DSP_boot_task: one caller, DSPAddTask')
check(len(bl_callers(ADDTASK)) == 1 and 0x801A1CE0 <= bl_callers(ADDTASK)[0] < 0x801A1DD0, 'DSPAddTask: one caller, __AXOutInitDSP')
bw = struct.unpack('>%dI' % (BSIZE // 4), code(BOOT, BSIZE))
stores = [x for x in bw if x >> 26 in STORES and (x >> 16) & 31 != 1]
check(not stores, f'__DSP_boot_task stores only to its own stack: {[hex(x) for x in stores]}')
# init-mail path of the handler: li r0,1; stw r0,0(r4); lwz r3,-19532(r13); lwz r12,40(r3); cmpwi; beq; mtctr; bctrl
check(code(0x801D5A30, 32) == bytes.fromhex('38000001 90040000 806DB3B4 81830028 2C0C0000 41820354 7D8903A6 4E800421'),
      'handler: state = 1, then task->+40 callback')
# GXDrawDone: no other place in the DOL builds the draw-done command (lis rX, 0x4500), so raising PE finish there
# covers every sender of the token.
senders = [adr[i] + 4 * k for i in range(7) for k in range(siz[i] // 4)
           if struct.unpack_from('>I', d, off[i] + 4 * k)[0] & 0xFC1FFFFF == 0x3C004500]
check(len(senders) == 1 and 0x801C4EA0 <= senders[0] < 0x801C4EA0 + 0xCC, f'one builder of BP 0x45: {[hex(a) for a in senders]}')
# 801DFBD0 is left recompiled: it only reaches Bluetooth if WUD is set up, and the one way into WUDInit goes
# through KPADInitEx, which is replaced.
def branches_to(target):      # b / bl
    out = []
    for i in range(7):
        for k in range(siz[i] // 4):
            pc = adr[i] + 4 * k; x = struct.unpack_from('>I', d, off[i] + 4 * k)[0]
            if x >> 26 == 18 and (pc + (((x & 0x3FFFFFC) ^ 0x2000000) - 0x2000000)) & 0xFFFFFFFF == target:
                out.append(pc)
    return out
def only_from(target, lo, size): c = branches_to(target); return len(c) == 1 and lo <= c[0] < lo + size
check(only_from(0x801F3190, 0x801DFA50, 0x70), 'WUDInit is entered only from WPADInit')
check(only_from(0x801DFA50, 0x801EDAF0, 0x444), 'WPADInit is entered only from KPADInitEx (hooked)')
hooked = {int(a, 16) for a, _, _ in decl}
check(0x801EDAF0 in hooked and 0x801F3C50 in hooked and 0x801DFBD0 not in hooked, 'hooks: KPADInitEx, WUD control; 801DFBD0 recompiled')
# DVD: DVDReadAbsAsyncPrio is the single read funnel (hooked); its callers are DVDReadAsyncPrio, DVDReadPrio and
# 801AE840 (not reached). Indirect references would show up as a data word equal to the address.
def within(cs, ranges): return all(any(lo <= c < lo + n for lo, n in ranges) for c in cs)
c = branches_to(0x801CECC0)
check(len(c) == 10 and within(c, [(0x801CAA30, 0xD0), (0x801CAB20, 0x128), (0x801AE840, 0x754)]),
      f'DVDReadAbsAsyncPrio callers: {[hex(x) for x in c]}')
c = branches_to(0x801CFAB0)
check(within(c, [(0x801CECC0, 0xE4), (0x801CEDB0, 0xE0), (0x801CF580, 0x238)]), f'__DVDPushWaitingQueue callers: {[hex(x) for x in c]}')
words = [struct.unpack_from('>I', d, off[i] + 4 * k)[0] for i in range(18) for k in range(siz[i] // 4) if off[i]]
check(0x801CECC0 not in words and 0x801CFAB0 not in words, 'no data word points at the DVD read funnel / queue push')
# DVDInit: li r0,0 then stw r0,-19752(r13) (FST offset shift = 0) with no branch between
w = struct.unpack('>85I', code(0x801CAD30, 0x154))
k = w.index(0x900DB2D8)                                   # stw r0,-19752(r13)
check(w[k - 4] == 0x38000000 and not any(x >> 26 in (16, 18) for x in w[k - 4:k]), 'DVDInit sets the FST shift to 0')
# REL modules: OSLink/OSLinkFixed are the only ways into the OSLink body; the game's loader is their only caller,
# OSUnlink has one caller (80160800). Nothing takes their address, in main.dol or in the prelinked modules.
check(branches_to(0x801B1C30) == [0x801B1F24, 0x801B1F40], f'OSLink body entered from: {[hex(x) for x in branches_to(0x801B1C30)]}')
c = branches_to(0x801B1F20) + branches_to(0x801B1F30)
check(len(c) == 4 and within(c, [(0x801605B0, 0x250)]), f'OSLink/OSLinkFixed callers: {[hex(x) for x in c]}')
c = branches_to(0x801B2190)
check(len(c) == 1 and within(c, [(0x80160800, 0x100)]), f'OSUnlink callers: {[hex(x) for x in c]}')
LINKS = (0x801B1C30, 0x801B1F20, 0x801B1F30, 0x801B2190)
check(not any(a in words for a in LINKS), 'no data word in main.dol points at OSLink / OSLinkFixed / OSUnlink / the body')
import os, re
if os.path.exists('private_rels/modules.toml'):
    t = open('private_rels/modules.toml').read()
    mods = re.findall(r'image = "([^"]+)"\nload_address = (0x[0-9A-Fa-f]+)', t)
    bad = []
    for img, la in mods:
        b = open('private_rels/' + img, 'rb').read(); base = int(la, 16)
        for k in range(0, len(b) - 3, 4):
            x = struct.unpack_from('>I', b, k)[0]; pc = base + k
            if x in LINKS or (x >> 26 == 18 and not x & 2 and (pc + (((x & 0x3FFFFFC) ^ 0x2000000) - 0x2000000)) & 0xFFFFFFFF in LINKS):
                bad.append(hex(pc))
    check(len(mods) == 4 and not bad, f'prelinked modules never branch to or point at OSLink / OSUnlink: {bad[:5]}')
# WPADGetInfoAsync 801E12C0 (HLE fills WPADInfo and calls back at once): two callers, the game's 8016F5D0 and
# 80173920 (callbacks 8016F590 / 801739B0 both treat 0 as success), nothing takes its address; the info layout comes from the status-report parser 801E6D10 (stores to the
# channel block +2104..+2127, then memcpy 24 bytes to the pending buffer); the game's copy 0x80377D08 and its
# request buffers 0x80377D68 are addressed only by 8016F460..8016F620, and the one reader returns byte +20.
c = branches_to(0x801E12C0)
check(len(c) == 2 and within(c, [(0x8016F5D0, 0x50), (0x80173920, 0x90)]), f'WPADGetInfoAsync callers: {[hex(x) for x in c]}')
check(0x801E12C0 not in words, 'no data word points at WPADGetInfoAsync')
pw = struct.unpack('>%dI' % (0x330 // 4), code(0x801E6D10, 0x330))
def d_form(op, rt, ra, disp): return (op << 26) | (rt << 21) | (ra << 16) | (disp & 0xFFFF)
need = [d_form(36, 0, 29, o) for o in (2104, 2108, 2112, 2116, 2120)] + [d_form(38, 0, 29, o) for o in (2124, 2125, 2127)] \
       + [d_form(38, 3, 29, 2126), d_form(14, 4, 29, 2104), d_form(14, 5, 0, 24)]   # stb r3(=0),2126; addi r4,r29,2104; li r5,24
check(all(x in pw for x in need), 'status parser 801E6D10 writes the WPADInfo fields at +2104.. and copies 24 bytes')
check(code(0x8016F460 + 0x20, 8) == bytes.fromhex('88630014 4E800020'), 'game reads WPADInfo battery: lbz r3,20(r3); blr')
refs = []
for i in range(7):
    for k in range(siz[i] // 4):
        x = struct.unpack_from('>I', d, off[i] + 4 * k)[0]
        if x >> 26 == 14 and (x & 0xFFFF) in (32008, 32104):          # addi rX,rY,0x7D08 / 0x7D68
            refs.append(adr[i] + 4 * k)
check(refs and within(refs, [(0x8016F460, 0x1C0)]), f'0x80377D08/68 addressed only by 8016F460..: {[hex(x) for x in refs]}')
# AX frames (wii_dsp.h): the stand-in DSP answers only __AXOutNewFrame's two mails. Every other sender of DSP mail
# (__DSPHandler, __DSP_exec_task) runs only from DSP interrupt 7, which is never raised, or is hooked (__DSP_boot_task).
for t, name in ((0x801D5720, 'DSPSendMailToDSP'), (0x801D56E0, 'DSPCheckMailToDSP')):
    c = branches_to(t)
    check(c and within(c, [(0x801A1940, 0x260), (0x801D5990, 0x42C), (0x801D5DC0, 0x1B0), (0x801D5F70, 0x18C)])
          and sum(0x801A1940 <= x < 0x801A1BA0 for x in c) == 2, f'{name} callers: {[hex(x) for x in c]}')
check(within(branches_to(0x801D5DC0), [(0x801D5990, 0x42C)]), f'__DSP_exec_task only from __DSPHandler: {[hex(x) for x in branches_to(0x801D5DC0)]}')
check(branches_to(0x801D5990) == [], '__DSPHandler is never branched to (interrupt 7 only)')
nw = code(0x801A1940, 0x260)
check(bytes.fromhex('3C80BABE') in nw and bytes.fromhex('38640080') in nw, '__AXOutNewFrame mails 0xBABE0080 (lis r4,0xBABE; addi r3,r4,128)')
c = branches_to(0x801D5880)
check(len(c) == 1 and within(c, [(0x801A1BA0, 0xB0)]), f'DSPAssertTask only from __AXOutAiCallback: {[hex(x) for x in c]}')
c = branches_to(0x8019F180)
check(len(c) == 1 and within(c, [(0x801A1DD0, 0x1F8)]), f'AIStartDMA only from __AXOutInit: {[hex(x) for x in c]}')
iw = struct.unpack('>59I', code(0x801A1CE0, 0xEC))
check(0x3CC0801A in iw and 0x38C61C60 in iw and 0x90DF002C in iw and 0x3FE08038 in iw and 0x3BFFCD00 in iw
      and [x for x in iw if x >> 21 == (15 << 5) | 6] == [0x3CC0801A] and [x for x in iw if x >> 21 == (14 << 5) | 6] == [0x38C61C60],
      '__AXOutInitDSP: r6 = 0x801A1C60 (only write of r6), stored at task(0x8037CD00) +44')
check(not any(a in words for a in (0x801D5720, 0x801D56E0, 0x801D5880, 0x8019F180)),
      'no data word points at the DSP mail / AIStartDMA hooks')
# AXFX reverb (0x801A3880) HLE: skipping it is only safe while the original leaves nothing behind except audio
# data: it must call nothing but the register save/restore helpers (no indirect calls), store only through
# registers (never r2/r13 small data), and form no absolute address (its only lis is 0x4330, the int->double
# constant, stored to its own frame). Then everything it writes is reached through its two arguments.
REV, RSIZE = 0x801A3880, 0x524
check(any(int(a, 16) == REV and int(n, 16) == RSIZE for a, n, _ in decl), 'AXFX reverb callback is hooked')
w = struct.unpack('>%dI' % (RSIZE // 4), code(REV, RSIZE))
calls, indirect, sda, lis = set(), [], [], []
for k, x in enumerate(w):
    pc, op, rs, ra = REV + 4 * k, x >> 26, (x >> 21) & 31, (x >> 16) & 31
    if op == 18 and x & 1: calls.add((pc + (((x & 0x3FFFFFC) ^ 0x2000000) - 0x2000000)) & 0xFFFFFFFF)
    if op == 19 and ((x >> 1) & 0x3FF) in (16, 528) and x & 1: indirect.append(f'{pc:08X}')     # bclrl / bcctrl
    if op in STORES and ra in (2, 13): sda.append(f'{pc:08X}')
    if op == 31 and ((x >> 1) & 0x3FF) in (151, 183, 215, 247, 407, 439, 663, 695, 727, 759, 983) and ra in (2, 13):
        sda.append(f'{pc:08X}')
    if op == 15: lis.append((pc, rs, ra, x & 0xFFFF))
check(w[-1] == 0x4E800020, 'reverb callback: the hooked size ends with its blr')
check(calls == {0x802DCD6C, 0x802DCDB8}, f'reverb callback calls only the save/restore helpers: {[hex(c) for c in sorted(calls)]}')
check(not indirect, f'reverb callback: no indirect calls {indirect}')
check(not sda, f'reverb callback: no stores to r2/r13 small data {sda}')
check([(rs, ra, imm) for _, rs, ra, imm in lis] == [(0, 0, 0x4330)], f'reverb callback: only lis r0,0x4330 {lis}')
check(w[5:9] == (0x8004010C, 0x2C000000, 0x41820010, 0x540007FA), 'reverb callback: skip path tests word +268, clears bit 1')
# callers: the SDK's AXFXReverbHiCallback (801A3450, a one-instruction function: b 801A3880, r3/r4 passed through)
# and two NW4R wrappers that pass r3 = a stack copy of the 3 AUX buffer pointers, r4 = object + 68 / + 72
def wd(a): return struct.unpack('>I', code(a, 4))[0]
callers = sorted(branches_to(REV))
check(callers == [0x801A3450, 0x8026C254, 0x8026C9DC], f'reverb callback callers: {[hex(c) for c in callers]}')
check(wd(0x801A3450) == 0x48000430 and wd(0x801A344C) == 0 and wd(0x801A3440) == 0x4E800020,
      'reverb callback: 801A3450 is a separate tail-call function (padding + previous blr before it)')
for c, off4 in ((0x8026C254, 68), (0x8026C9DC, 72)):
    before = [wd(c - 4 * k) for k in range(1, 9)]
    check(0x38610008 in before and (0x38840000 | off4) in before and
          {0x80050000, 0x80050004, 0x80050008} <= set(before) and {0x90010008, 0x9001000C, 0x90010010} <= set(before),
          f'reverb caller {c:08X}: r3 = r1+8 with the 3 buffer pointers from r5, r4 = r4+{off4}')

print(f'nsmbw hook tests: {OK} passed, {BAD} failed')
sys.exit(1 if BAD else 0)
