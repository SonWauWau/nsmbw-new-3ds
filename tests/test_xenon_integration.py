#!/usr/bin/env python3
"""Integration test through the REAL patched XenonRecomp binary (not the mock).
A tiny DOL with psq_st / psq_stu / psq_l / psq_lu / psq_stx, a zero word and an undecodable word is
recompiled, the generated C++ is checked line by line, then compiled with the patched ppc_context.h
and executed: stores must land in guest memory (big-endian floats) and the undecodable word must trap.
What it proves: the XenonRecomp build at $XENONRECOMP_DIR (default ~/XenonRecomp) emits code for every
word and the emitted psq code computes what the Python expectations below say. It does NOT prove
Broadway accuracy (no Dolphin reference involved).
usage: python3 test_xenon_integration.py"""
import os, re, shutil, struct, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
XR = os.environ.get('XENONRECOMP_DIR', os.path.expanduser('~/XenonRecomp'))
BIN = f'{XR}/build/XenonRecomp/XenonRecomp'
OK = BAD = 0
def check(c, m):
    global OK, BAD
    if c: OK += 1
    else: BAD += 1; print('FAIL', m)
def run(cmd, **kw): return subprocess.run(cmd, capture_output=True, text=True, **kw)
if not os.path.exists(BIN):
    print(f'FAIL XenonRecomp binary not found at {BIN} (set XENONRECOMP_DIR)'); sys.exit(1)

def psq(op, fs, d, a, w, i): return (op << 26) | (fs << 21) | (a << 16) | (w << 15) | (i << 12) | (d & 0xFFF)
def psqx(fs, a, b, w, i, xo): return (4 << 26) | (fs << 21) | (a << 16) | (b << 11) | (w << 10) | (i << 7) | (xo << 1)
F1 = [
    0x38A30001,                 # addi r5, r3, 1           (Xenon path still works)
    (20 << 26) | (4 << 21) | (7 << 16) | (0 << 11) | (0 << 6) | (0 << 1) | 1,    # rlwimi. r7, r4, 0, 0, 0 -> r7 bit 0 from r4, CR0 = lt
    (20 << 26) | (3 << 21) | (8 << 16) | (8 << 11) | (24 << 6) | (31 << 1),      # rlwimi  r8, r3, 8, 24, 31 (upstream path, CR0 untouched)
    psq(60, 1, 8, 3, 0, 0),     # psq_st  f1, 8(r3), 0, 0  -> ps0, ps1 at r3+8, r3+12
    psq(61, 2, 16, 4, 1, 0),    # psq_stu f2, 16(r4), 1, 0 -> ps0 at r4+16, r4 += 16
    psq(56, 3, 8, 3, 0, 0),     # psq_l   f3, 8(r3), 0, 0  -> f3 = f1
    psq(57, 4, 0, 4, 1, 0),     # psq_lu  f4, 0(r4), 1, 0  -> f4 = (f2.ps0, 1.0)
    psqx(2, 3, 6, 0, 0, 7),     # psq_stx f2, r3, r6, 0, 0 -> ps0, ps1 at r3+r6
    0x4E800020,                 # blr
    0x00000000,                 # padding after blr: illegal opcode 0
    0x00001234,                 # undecodable, non-zero
]
F2 = [0x00000000]               # a function that is only an illegal word: must trap when run
F3 = [0x4E800020]               # DOL entry point (XenonRecomp names it _xstart)
A2 = 0x80004000 + 4 * len(F1); A3 = A2 + 4; A4 = A3 + 4
UND = A2 - 4                    # address of the 0x00001234 word
def b_(src, dst): return (18 << 26) | ((dst - src) & 0x3FFFFFC)
def ble(src, dst): return (16 << 26) | (4 << 21) | (1 << 16) | ((dst - src) & 0xFFFC)   # bc 4,gt (cr0)
def addi(d, a, v): return (14 << 26) | (d << 21) | (a << 16) | (v & 0xFFFF)
def cmplwi(a, v): return (10 << 26) | (a << 16) | v
# F4: the shape of NSMBW sub_801C7E00 (WII-PATCH 4c), NOT in the config, so upstream analyses it itself:
# three ble into +0x3C, `b +0x38`, three dead `b +0x3C` stubs, `li r6,0`, shared tail that pops the frame.
# Upstream splits it at the unreached stubs: 7E00 | 2C | 30 | 34 | 38, and the ble's become ERROR + return
# (frame not popped). After 4c it must be one function: r3 = r6 + 100 and r1 restored.
F4 = [addi(6, 3, -1), 0x9421FFC0,                                 # addi r6,r3,-1 ; stwu r1,-64(r1)
      cmplwi(6, 2), ble(A4 + 0x0C, A4 + 0x3C),
      addi(6, 3, -5), cmplwi(6, 2), ble(A4 + 0x18, A4 + 0x3C),
      addi(6, 3, -9), cmplwi(6, 2), ble(A4 + 0x24, A4 + 0x3C),
      b_(A4 + 0x28, A4 + 0x38),
      b_(A4 + 0x2C, A4 + 0x3C), b_(A4 + 0x30, A4 + 0x3C), b_(A4 + 0x34, A4 + 0x3C),
      addi(6, 0, 0),                                              # 0x38: li r6,0
      addi(3, 6, 100), addi(1, 1, 64), 0x4E800020]                # 0x3C: addi r3,r6,100 ; addi r1,r1,64 ; blr
A5 = A4 + 4 * len(F4)
# F5 -> middle of F6, both config functions: may not be merged, so the branch must trap (not return).
F5 = [b_(A5, A5 + 8)]
F6 = [addi(3, 0, 1), 0x4E800020]
A6 = A5 + 4
# WII-PATCH 4d, the shape of NSMBW sub_8006CFE0: G1 ends with `b G2`, the next function; nothing in this
# section enters G2 otherwise, so upstream makes G1+G2 one function. A SECOND text section (like a REL
# module) enters G2 with `b` (H1) and `bl` (H2): G2 must become a function start. G3 falls through into G4;
# H3 enters G4 from the other section: no split possible (the head would fall into it) -> logged + trap, and
# that cross-section branch must not tie a merge run spanning both sections.
G1A = A6 + 4 * len(F6)
G1 = [addi(3, 3, 1), addi(4, 0, 0), addi(0, 0, -1), 0]; G2A = G1A + 16; G1[3] = b_(G1A + 12, G2A)
G2 = [0x9421FFF0, 0x7C0802A6, 0x90010014, addi(3, 3, 10),         # stwu r1,-16(r1); mflr r0; stw r0,20(r1)
      0x80010014, 0x7C0803A6, addi(1, 1, 16), 0x4E800020]         # lwz r0,20(r1); mtlr r0; addi r1,r1,16; blr
G3A = G2A + 4 * len(G2); G3 = [addi(3, 3, 1)]; G4A = G3A + 4
G4 = [addi(3, 3, 2), 0x4E800020]
# WII-PATCH 4e, the shape of NSMBW 8010CEF0: K1 ends with `b K2`, the next function, which has its own frame;
# K0 (another function, same section) tail-calls K2 with `b`. No bl, no other section: only the prologue rule
# can make K2 a start. K5: a prologue reached only by a `b` from inside its own function must NOT split.
# Upstream folds K2 into K1 only with a head as long as 8010CED0's (b at +0x1C; with a 2-word head it splits by itself).
KA = G4A + 4 * len(G4); K1A = KA + 8
K1 = [addi(3, 3, 1)] + [addi(0, 0, 0)] * 6 + [0]; K2A = K1A + 4 * len(K1); K1[-1] = b_(K2A - 4, K2A)
K0 = [addi(3, 3, 100), b_(KA + 4, K2A)]
K2 = [0x9421FFF0, 0x7C0802A6, 0x90010014, addi(3, 3, 10), 0x80010014, 0x7C0803A6, addi(1, 1, 16), 0x4E800020]
K5A = K2A + 4 * len(K2)
K5P = K5A + 0x20                                                 # same shape as K1, but no b from outside reaches K5P
K5 = [addi(3, 3, 1)] + [addi(0, 0, 0)] * 6 + [b_(K5A + 0x1C, K5P), 0x9421FFF0, addi(3, 3, 7), addi(1, 1, 16), 0x4E800020]
# WII-PATCH 4f: rlwinm emitted as rotl32 & (uint32_t)mask (32-bit GPR storage). Includes a wrapping mask
# (MB > ME: the PPC64 mask has upper bits set) and a record form.
def rlwinm(a, s_, sh, mb, me, rc=0): return (21 << 26) | (s_ << 21) | (a << 16) | (sh << 11) | (mb << 6) | (me << 1) | rc
R1A = K5A + 4 * len(K5)
R1 = [rlwinm(4, 3, 8, 0, 31), rlwinm(5, 3, 4, 24, 31), rlwinm(6, 3, 30, 2, 31), rlwinm(7, 3, 16, 28, 3),
      rlwinm(8, 3, 0, 0, 0, 1), 0x4E800020]
def rl_ref(x, sh, mb, me):
    r = ((x << sh) | (x >> (32 - sh))) & 0xFFFFFFFF if sh else x
    m = 0
    for b in range(32):
        if (mb <= me and mb <= b <= me) or (mb > me and (b >= mb or b <= me)): m |= 1 << (31 - b)
    return r & m
# WII-PATCH 4i, functions that only a pointer reaches (NSMBW 80095520, 801FC480): P1 = `b P0` stands in a data table,
# the address of P2 is built with lis/addi in P3; both touch their neighbour, so 4b merges them into P0. P5: a data word that
# looks like the address of P5's second half by chance; a branch leads over the cut, it must stay whole. P6: a jump table; its
# labels are data words too and must not become functions.
P0A = R1A + 4 * len(R1); P0 = [addi(3, 3, 1), 0x4E800020]
P1A = P0A + 8; P1 = [b_(P1A, P0A)]
P2A = P1A + 4; P2 = [addi(3, 3, 3), b_(P2A + 4, P0A)]
P3A = P2A + 8; P3 = [(15 << 26) | (4 << 21) | (((P2A + 0x8000) >> 16) & 0xFFFF), addi(4, 4, P2A & 0xFFFF), 0x4E800020]
P5A = P3A + 12; P5T = P5A + 0x10
P5 = [cmplwi(3, 4), ble(P5A + 4, P5T + 4), addi(3, 3, 1), 0x4E800020, addi(3, 3, 16), addi(3, 3, 32), b_(P5T + 8, P5A + 8)]
P6A = P5A + 4 * len(P5); P6B = P6A + 8
P6 = [0x7C0903A6 | (5 << 21), addi(4, 0, 0), 0x4E800420, addi(3, 3, 10), 0x4E800020, addi(3, 3, 20), 0x4E800020]   # mtctr r5 ; bctr on r3
DATA = 0x80009000
data = struct.pack('>8I', P1A, P5T, P6B + 4, P6B + 12, 0x12345678, 0, 0, 0)
RX = 0x12345687
RL_EXPECT = 'R1 ' + ' '.join('%08X' % rl_ref(RX, *c) for c in ((8, 0, 31), (4, 24, 31), (30, 2, 31), (16, 28, 3), (0, 0, 0))) + ' eq 1'
T1 = 0x80008000
def bl_(src, dst): return b_(src, dst) | 1
H1 = [b_(T1, G2A)]; H2 = [bl_(T1 + 4, G2A), 0x4E800020]; H3 = [b_(T1 + 12, G4A)]
text = b''.join(struct.pack('>I', w) for w in F1 + F2 + F3 + F4 + F5 + F6 + G1 + G2 + G3 + G4 + K0 + K1 + K2 + K5 + R1 + P0 + P1 + P2 + P3 + P5 + P6)   # packed: gaps would become auto functions
text1 = b''.join(struct.pack('>I', w) for w in H1 + H2 + H3)
off = [0] * 18; addr = [0] * 18; size = [0] * 18
off[0], addr[0], size[0] = 0x100, 0x80004000, len(text)
off[1], addr[1], size[1] = 0x100 + len(text), T1, len(text1)
off[7], addr[7], size[7] = off[1] + len(text1), DATA, len(data)
hdr = struct.pack('>18I18I18I', *off, *addr, *size) + struct.pack('>III', 0x80400000, 0x100, A3)

T = tempfile.mkdtemp()
open(f'{T}/main.dol', 'wb').write(hdr.ljust(0x100, b'\0') + text + text1 + data)
os.makedirs(f'{T}/ppc')
open(f'{T}/cfg.toml', 'w').write(f'''[main]
file_path = "main.dol"
out_directory_path = "ppc"
switch_table_file_path = "sw.toml"
skip_lr = false
skip_msr = false
ctr_as_local = false
xer_as_local = false
reserved_as_local = false
cr_as_local = false
non_argument_as_local = false
non_volatile_as_local = false
functions = [
    {{ address = 0x80004000, size = 0x{4 * len(F1):X} }},
    {{ address = 0x{A2:X}, size = 0x{4 * len(F2):X} }},
    {{ address = 0x{A3:X}, size = 0x{4 * len(F3):X} }},
    {{ address = 0x{A5:X}, size = 0x{4 * len(F5):X} }},
    {{ address = 0x{A6:X}, size = 0x{4 * len(F6):X} }},
    {{ address = 0x{P6A:X}, size = 0x{4 * len(P6):X} }},
]
''')
open(f'{T}/sw.toml', 'w').write(f'[[switch]]\nbase = 0x{P6B:X}\nr = 3\nlabels = [0x{P6B + 4:X}, 0x{P6B + 12:X}]\n')
r = run([BIN, f'{T}/cfg.toml', f'{XR}/XenonUtils/ppc_context.h'], cwd=T)
log = r.stdout + r.stderr
check(r.returncode == 0, 'XenonRecomp runs: ' + log[-1500:])
check('Unrecognized instruction' not in log and 'Unable to decode' not in log, 'no unrecognized / silently undecoded words in log')
check('RC bit enabled but no comparison' not in log, 'every Rc=1 instruction sets CR (rlwimi.): ' + log[-800:])
check(f'WII-PATCH: undecodable word 00001234 at {UND:X} -> trap' in log, 'non-zero undecodable word logged with address')
check('WII-PATCH: 1 zero word(s) in sub_80004000 -> trap' in log and f'WII-PATCH: 1 zero word(s) in sub_{A2:X} -> trap' in log and log.count('zero word(s)') == 2, 'zero words counted per function')
check(f'WII-PATCH: run {A4:X}-{A4 + 4 * len(F4):X} merged (5 functions)' in log, 'split F4 (5 pieces) merged into one run: ' + log[-1500:])
check(f'WII-PATCH: run {A5:X}-{A6 + 8:X} kept apart: {A6:X} is a config function' in log, 'F5 -> middle of config F6 kept apart')
check(f'WII-PATCH: unresolved branch at {A5:X} -> {A5 + 8:X}, trap' in log, 'F5 unresolved branch logged')
check(f'WII-PATCH: entry {G2A:X} splits sub_{G1A:X}' in log, 'G2 (entered by b and bl from the other section) splits G1: ' + log[-1500:])
check(f'WII-PATCH: entry {G4A:X} inside sub_{G3A:X} not split' in log, 'G4 (G3 falls into it) is not split, logged')
check(f'WII-PATCH: unresolved branch at {T1 + 12:X} -> {G4A:X}, trap' in log and log.count('unresolved branch') == 2, 'exactly two unresolved branches (F5, H3)')
check(f'WII-PATCH: entry {K2A:X} splits sub_{K1A:X}' in log, 'K2 (prologue, tail-called by K0 in the same section) splits K1: ' + log[-1500:])
check(f'entry {K5P:X}' not in log, 'K5 (prologue entered only from inside) is not split')
check(f'-> {K2A:X}, trap' not in log, 'K0 -> K2 is a proper tail call, not an unresolved branch')
check(not re.search(r'run 8000[4-7][0-9A-F]{3}-8000[89]', log), 'no merge run spans both text sections')
check(f'WII-PATCH: pointer target {P1A:X} splits sub_{P0A:X}' in log, 'P1 (thunk in a data table) is a function: ' + log[-1500:])
check(f'WII-PATCH: pointer target {P2A:X} splits sub_' in log, 'P2 (address built with lis/addi) is a function')
check(f'WII-PATCH: pointer target {P5T:X} inside sub_{P5A:X} not split: {P5A + 4:X} branches across it' in log, 'P5 stays whole, logged')
check('WII-PATCH: 2 functions split at pointer targets, 1 left alone' in log, 'nothing else is split (jump table labels are no functions)')
src = ''.join(open(f'{T}/ppc/{f}').read() for f in sorted(os.listdir(f'{T}/ppc')) if f.startswith('ppc_recomp.') and f.endswith('.cpp'))
body = src[src.index('PPC_FUNC_IMPL(__imp__sub_80004000)'):]
body = body[:body.index('\n}\n')]
check(re.search(r'// rlwimi\. r7, r4, 0, 0, 0\n[^\n]*\.lt = ', body) is not None, 'rlwimi. emitted by wii_emit with a CR0 update: ' + body[:1200])
for mn in ('psq_st f1', 'psq_stu f2', 'psq_l f3', 'psq_lu f4', 'psq_stx f2'):
    m = re.search(r'// ' + re.escape(mn) + r'[^\n]*\n\t([^\n]*)', body)
    check(m is not None and 'wii_psq_' in m.group(1), f'{mn} has code: ' + (m.group(0) if m else body[:800]))
lines = src.split('\n')
for k, ln in enumerate(lines):     # every comment-only .long must be followed by a trap
    if re.match(r'\s*// \.long', ln):
        check(k + 1 < len(lines) and '__builtin_trap()' in lines[k + 1], f'.long without trap: {ln} / {lines[k + 1] if k + 1 < len(lines) else ""}')
f4 = src[src.index(f'PPC_FUNC_IMPL(__imp__sub_{A4:X})'):]; f4 = f4[:f4.index('\n}\n')]
check('ERROR' not in f4 and f4.count(f'goto loc_{A4 + 0x3C:X};') == 6 and f'loc_{A4 + 0x38:X}:' in f4, 'F4 is one function with labels, no ERROR: ' + f4[:600])
check(all(f'PPC_FUNC_IMPL(__imp__sub_{A4 + o:X})' not in src for o in (0x2C, 0x30, 0x34, 0x38)), 'merged-away pieces have no function body')
check(src.count(f'ctx.lr = 0x{A5:X}; __builtin_trap();') == 1, 'unresolved branch traps with lr = site')
check(f'PPC_FUNC_IMPL(__imp__sub_{G2A:X})' in src and f'PPC_FUNC_IMPL(__imp__sub_{G4A:X})' not in src, 'sub_G2 exists, sub_G4 does not')
check(src.count('__builtin_rotateleft32(ctx.r3.u32, 16) & 0xF000000F;') == 1 and 'rotateleft64' not in src, 'rlwinm emitted as 32-bit rotate with a 32-bit mask')
check(f'PPC_FUNC_IMPL(__imp__sub_{K2A:X})' in src and f'PPC_FUNC_IMPL(__imp__sub_{K5P:X})' not in src, 'sub_K2 exists, K5 stays whole')
check(src.count(f'ctx.lr = 0x{UND:X}; __builtin_trap();') == 1 and src.count(f'ctx.lr = 0x{A2:X}; __builtin_trap();') == 1, 'traps carry the guest address in lr')

# ---- run the generated code ----
main = r'''#include "ppc_recomp_shared.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
extern "C" { void wii_mem_init(uint8_t*, uint8_t*); uint32_t wii_load_u32(uint32_t); }
static uint8_t m1[24 << 20], m2[64 << 20];
int main(int argc, char** argv)
{
    wii_mem_init(m1, m2);
    PPCContext ctx{}; ctx.fpscr.loadFromHost();
    uint8_t* base = nullptr;
    if (argc > 1 && argv[1][0] == 'u') { sub_%X(ctx, base); puts("trap did not fire"); return 0; }
    if (argc > 1 && argv[1][0] == 'b') { sub_A5(ctx, base); puts("trap did not fire"); return 0; }
    if (argc > 1 && argv[1][0] == 'x') { sub_H3(ctx, base); puts("trap did not fire"); return 0; }
    ctx.r3.u64 = 5; sub_G1(ctx, base); printf("G1 %u ", ctx.r3.u32);
    ctx.r3.u64 = 5; sub_H1(ctx, base); printf("H1 %u ", ctx.r3.u32);
    ctx.r3.u64 = 5; sub_H2(ctx, base); printf("H2 %u\n", ctx.r3.u32);
    ctx.r1.u64 = 0x80200000; ctx.r3.u64 = 5; sub_K0(ctx, base); printf("K0 %u %08X ", ctx.r3.u32, ctx.r1.u32);
    ctx.r1.u64 = 0x80200000; ctx.r3.u64 = 5; sub_K1(ctx, base); printf("K1 %u %08X ", ctx.r3.u32, ctx.r1.u32);
    ctx.r3.u64 = 0x12345687; sub_R1(ctx, base);
    printf("R1 %08X %08X %08X %08X %08X eq %d\n", ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32, ctx.cr0.eq);
    ctx.r1.u64 = 0x80200000; ctx.r3.u64 = 5; sub_K5(ctx, base); printf("K5 %u %08X\n", ctx.r3.u32, ctx.r1.u32);
    ctx.r3.u64 = 5; PPC_LOOKUP_P(ctx, base); printf("P1 %u ", ctx.r3.u32); ctx.r3.u64 = 5; sub_P2(ctx, base); printf("P2 %u ", ctx.r3.u32);
    ctx.r3.u64 = 3; sub_P5(ctx, base); printf("P5 %u ", ctx.r3.u32); ctx.r3.u64 = 1; sub_P6(ctx, base); printf("P6 %u\n", ctx.r3.u32);
    static const unsigned sels[] = { 2, 6, 11, 0, 4 };   // ble paths x3, fall-through to li r6,0 x2
    for (unsigned sel : sels) {
        ctx.r1.u64 = 0x80200000; ctx.r3.u64 = sel; sub_A4(ctx, base);
        printf("sel %u r3 %u r1 %08X\n", sel, ctx.r3.u32, ctx.r1.u32);
    }
    ctx.r3.u64 = 0x80100000; ctx.r4.u64 = 0x80100100; ctx.r6.u64 = 0x40; ctx.r7.u64 = 0x00ABCDEF; ctx.r8.u64 = 0x12345600;
    ctx.f1.ps0 = 1.5; ctx.f1.ps1 = -2.0; ctx.f2.ps0 = 0.25; ctx.f2.ps1 = 3.0;
    sub_80004000(ctx, base);
    printf("mem %08X %08X %08X %08X %08X\n", wii_load_u32(0x80100008), wii_load_u32(0x8010000C), wii_load_u32(0x80100110),
           wii_load_u32(0x80100040), wii_load_u32(0x80100044));
    printf("r7 %08X r8 %08X cr0 %d%d%d\n", ctx.r7.u32, ctx.r8.u32, ctx.cr0.lt, ctx.cr0.gt, ctx.cr0.eq);
    printf("r4 %08X r5 %08X f3 %g %g f4 %g %g\n", ctx.r4.u32, ctx.r5.u32, (double)ctx.f3.ps0, (double)ctx.f3.ps1, (double)ctx.f4.ps0, (double)ctx.f4.ps1);
}
'''
open(f'{T}/ppc/main.cpp', 'w').write(main.replace('sub_%X', f'sub_{A2:X}').replace('sub_A4', f'sub_{A4:X}').replace('sub_A5', f'sub_{A5:X}')
    .replace('sub_H3', f'sub_{T1 + 12:X}').replace('sub_G1', f'sub_{G1A:X}').replace('sub_H1', f'sub_{T1:X}').replace('sub_H2', f'sub_{T1 + 4:X}')
    .replace('sub_K0', f'sub_{KA:X}').replace('sub_K1', f'sub_{K1A:X}').replace('sub_K5', f'sub_{K5A:X}').replace('sub_R1', f'sub_{R1A:X}')
    .replace('PPC_LOOKUP_P', f'sub_{P1A:X}').replace('sub_P2', f'sub_{P2A:X}').replace('sub_P5', f'sub_{P5A:X}').replace('sub_P6', f'sub_{P6A:X}'))
fmap = open(f'{T}/ppc/ppc_func_mapping.cpp').read()
check(all(f'{{ 0x{x:X}, sub_{x:X} }}' in fmap for x in (P1A, P2A)) and f'0x{P5T:X},' not in fmap, 'the function table knows P1 and P2 (indirect calls find them)')
W = f'{XR}/XenonUtils/wii'
cpps = [f'{T}/ppc/{f}' for f in sorted(os.listdir(f'{T}/ppc')) if f.endswith('.cpp')]
cxx, cc = (('clang++', 'clang') if shutil.which('clang++') else ('g++', 'gcc'))   # same compiler family as build_launcher.sh
objs = []
for c in ('wii_mem', 'wii_hle', 'wii_funcs'):
    r = run([cc, '-std=c11', '-O1', '-w', f'-I{W}', '-c', f'{W}/{c}.c', '-o', f'{T}/{c}.o']); check(r.returncode == 0, f'{c}.c compiles: ' + r.stderr[:800])
    objs.append(f'{T}/{c}.o')
r = run([cxx, '-std=c++20', '-O1', '-w', '-fno-strict-aliasing', f'-I{T}/ppc', f'-I{XR}/XenonUtils', f'-I{W}', f'-I{XR}/thirdparty/simde',
         *cpps, *objs, '-lm', '-o', f'{T}/run'])
check(r.returncode == 0, 'generated code compiles: ' + r.stderr[:2000])
if r.returncode == 0:
    r = run([f'{T}/run']); out = r.stdout.strip(); print('   ', out.replace('\n', '\n    '))
    f = lambda x: '%08X' % struct.unpack('>I', struct.pack('>f', x))[0]
    check(r.returncode == 0 and f'mem {f(1.5)} {f(-2.0)} {f(0.25)} {f(0.25)} {f(3.0)}' in out, 'psq_st / psq_stu / psq_stx stored big-endian floats')
    check('r7 80ABCDEF r8 12345680 cr0 100' in out, 'rlwimi. result + CR0 lt, plain rlwimi leaves CR0 alone')
    check('r4 80100110 r5 80100001 f3 1.5 -2 f4 0.25 1' in out, 'update forms + loads + addi')
    check('sel 2 r3 101 r1 80200000' in out and 'sel 6 r3 101 r1 80200000' in out and 'sel 11 r3 102 r1 80200000' in out
          and 'sel 0 r3 100 r1 80200000' in out and 'sel 4 r3 100 r1 80200000' in out, 'merged F4: every path computes r6+100 and pops its frame')
    r = run([f'{T}/run', 'undecodable'])
    check(r.returncode < 0 and 'did not fire' not in r.stdout, f'undecodable word traps at run time (rc {r.returncode})')
    r = run([f'{T}/run', 'branch'])
    check(r.returncode < 0 and 'did not fire' not in r.stdout, f'unresolved branch traps at run time (rc {r.returncode})')
    check('P1 6 P2 9 P5 36 P6 21' in out, 'pointer-only functions, the function left whole and the jump table run right')
    check('G1 16 H1 15 H2 15' in out, 'G1 tail-calls the split G2; b and bl from the other section reach G2')
    check('K0 115 80200000 K1 16 80200000 ' in out and 'K5 13 80200000' in out, 'K0 and K1 reach the split K2 (frame popped), K5 runs whole')
    check(RL_EXPECT in out, f'rlwinm results (rotl32 & mask, wrapping mask, record form): expected {RL_EXPECT}')
    r = run([f'{T}/run', 'x'])
    check(r.returncode < 0 and 'did not fire' not in r.stdout, f'cross-section branch into a fall-through traps (rc {r.returncode})')
print(f'xenon integration tests: {OK} passed, {BAD} failed')
shutil.rmtree(T) if not os.environ.get("KEEP") else print(T)
sys.exit(1 if BAD else 0)
