#!/usr/bin/env python3
import os, shutil, struct, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
OK = BAD = 0
def check(c, m):
    global OK, BAD
    if c: OK += 1
    else: BAD += 1; print('FAIL', m)
def run(cmd, **kw): return subprocess.run(cmd, capture_output=True, text=True, **kw)
T = tempfile.mkdtemp()

# ---------------- memdiff ----------------
a = bytearray(os.urandom(0x100000)); b = bytearray(a)
for off in (0x1000, 0x1004, 0x1010): b[off] ^= 0xFF               # one range (gaps <= 16 merge)
for off in range(0x5000, 0x5040): b[off] ^= 0x55                   # 64-byte range
b[0x9000] ^= 1                                                     # lone byte, will be ignored
open(f'{T}/a.raw', 'wb').write(a); open(f'{T}/b.raw', 'wb').write(b)
open(f'{T}/sym.map', 'w').write('80001000 00000100 80001000 4 dAcPy_c::update\n80005000 00000080 80005000 4 g_heapBlock\n')
r = run(['/tmp/memdiff', f'{T}/a.raw', f'{T}/b.raw', '--map', f'{T}/sym.map', '--ignore', '0x80009000', '0x80009001'])
print('   ' + r.stdout.strip().replace('\n', '\n    '))
check(r.returncode == 1, 'memdiff exit 1 on difference')
check('2 differing range(s), 67 differing bytes (81 spanned)' in r.stdout, 'ranges merged + ignore applied')
check('0x80005000-0x80005040 (64 bytes) in g_heapBlock+0x0' in r.stdout, 'biggest range first, symbolized')
check('0x80001000-0x80001011 (17 bytes) in dAcPy_c::update+0x0' in r.stdout, 'gap merge')
check(r.stdout.index('0x80005000') < r.stdout.index('0x80001000'), 'sorted by size')
r = run(['/tmp/memdiff', f'{T}/a.raw', f'{T}/a.raw']); check(r.returncode == 0 and '0 differing range(s)' in r.stdout, 'identical -> exit 0')
r = run(['/tmp/memdiff', f'{T}/a.raw']); check(r.returncode == 2, 'usage error -> exit 2')

# ---------------- function snapshots through the patched mock build ----------------
mock = f'{T}/mock'
run([sys.executable, f'{HERE}/make_mock_xr.py', mock])
r = run([sys.executable, f'{HERE}/apply_wii_patch.py', mock]); assert r.returncode == 0, r.stdout
shutil.copy(f'{HERE}/wii_validate.h', f'{mock}/XenonUtils/wii/')
# "recompiled game": the emitted reference programs as PPC functions at known guest addresses
NP = 6
gen = open(f'{HERE}/progs_gen.inc').read().replace('(Ctx& ctx)', '(PPCContext& ctx)')
gen = gen[:gen.index('static void (*const progs[])')]
fns = ''.join(f'PPC_FUNC(sub_{0x80004000 + p * 0x100:X}) {{ prog_{p}(ctx); }}\n' for p in range(NP))
maps = ''.join(f'    {{ 0x{0x80004000 + p * 0x100:X}, sub_{0x80004000 + p * 0x100:X} }},\n' for p in range(NP))
open(f'{T}/game.cpp', 'w').write(f'''#define PPC_CONFIG_H_INCLUDED
#include <ppc_context.h>
struct PPCFuncMapping {{ size_t guest; PPCFunc* host; }};
static uint64_t fixed_tb(void) {{ return 0x123456789ABCDEF0ull; }}
static int tb_init = (wii_timebase_hook = fixed_tb, wii_msr = 0, 0);
{gen}
{fns}
PPCFuncMapping PPCFuncMappings[] = {{
{maps}    {{ 0, nullptr }}
}};
''')
main = open(f'{HERE}/wii_validate_main.cpp').read().replace('#include <ppc_context.h>', '#define PPC_CONFIG_H_INCLUDED\n#include <ppc_context.h>\nstruct PPCFuncMapping { size_t guest; PPCFunc* host; };')
open(f'{T}/validate_main.cpp', 'w').write(main)
W = f'{mock}/XenonUtils/wii'
r = run(['g++', '-std=c++17', '-O1', '-w', f'-I{mock}/XenonUtils', f'-I{W}', f'-I{mock}', '-x', 'c', f'{W}/wii_mem.c', f'{W}/wii_hle.c', f'{W}/wii_funcs.c',
         '-x', 'c++', f'{T}/game.cpp', f'{T}/validate_main.cpp', '-lm', '-o', f'{T}/wii_validate'])
check(r.returncode == 0, 'validator builds into the game: ' + r.stderr[:2000])

pb = open(f'{HERE}/progs.bin', 'rb').read(); mb = open(f'{HERE}/mem.bin', 'rb').read(); mf = open(f'{HERE}/mem_final.bin', 'rb').read()
RB, RSIZE = 0x100000, 0x4000
def dbl_hex(single_bits): return '%016X' % struct.unpack('<Q', struct.pack('<d', struct.unpack('<f', struct.pack('<I', single_bits))[0]))[0]
def write_snap(path, regs, fpr0, fpr1, gqr, cr, mem, pc=None, extra='', msr=True):
    dump = bytearray(RB + RSIZE); dump[RB:] = mem
    open(path + '.raw', 'wb').write(dump)
    L = ['# written by test_validate.py the way you would from Dolphin']
    if pc is not None: L.append(f'pc 0x{pc:08X}')
    L += [f'r{i} 0x{v:08X}' for i, v in enumerate(regs)]
    L += [f'f{i} {dbl_hex(fpr0[i])} {dbl_hex(fpr1[i])}' for i in range(32)]
    L += [f'gqr{i} 0x{v:08X}' for i, v in enumerate(gqr)]
    L += [f'cr 0x{cr:08X}'] + (['msr 0x0'] if msr else []) + [f'mem1 {os.path.basename(path)}.raw', extra]
    open(path, 'w').write('\n'.join(L) + '\n')
snaps = []
for p in range(NP):
    w = struct.unpack_from('<236I', pb, p * 236 * 4)   # record layout: gen_emit_tests.py (first 218 words: regs/fprs/gqr/cr/hash; then CA in/out + 16 SRs)
    x = w[104:]
    cr = sum(x[96 + i] << (28 - 4 * i) for i in range(8))
    e, o = f'{T}/p{p}_entry.snap', f'{T}/p{p}_exit.snap'
    write_snap(e, w[64:96], w[0:32], w[32:64], w[96:104], 0, mb[p * RSIZE:(p + 1) * RSIZE], pc=0x80004000 + p * 0x100, extra=f'xer 0x{w[218] << 29:08X}')   # initial CA (addc/subfze read it)
    write_snap(o, x[64:96], x[0:32], x[32:64], x[104:112], cr, mf[p * RSIZE:(p + 1) * RSIZE], msr=False, extra=f'xer 0x{w[219] << 29:08X}')   # MSR changes are already visible via mfmsr in GPRs
    snaps.append((e, o, x, cr, p))
    r = run([f'{T}/wii_validate', e, o])
    check(r.returncode == 0 and 'match' in r.stdout and 'MISMATCH' not in r.stdout, f'program {p} matches its reference snapshot: {r.stdout[-300:]}')

e, o, x, cr, p = snaps[0]
def tampered(fn, extra=''):
    t = o + '.t'; s = open(o).read(); s = fn(s); open(t, 'w').write(s + extra); return t
t = tampered(lambda s: s.replace(f'r5 0x{x[64 + 5]:08X}', f'r5 0x{x[64 + 5] ^ 0x10:08X}'))
r = run([f'{T}/wii_validate', e, t]); print('    ' + r.stdout.strip())
check(r.returncode == 1 and f'r5: dolphin 0x{x[64 + 5] ^ 0x10:08X}, recompiled 0x{x[64 + 5]:08X}' in r.stdout, 'GPR mismatch reported')
t = tampered(lambda s: s.replace(f'f3 {dbl_hex(x[3])} {dbl_hex(x[35])}', f'f3 {dbl_hex(x[3])} 0'))
r = run([f'{T}/wii_validate', e, t]); check(r.returncode == 1 and 'f3: dolphin' in r.stdout, 'ps1 mismatch reported')
t = tampered(lambda s: s.replace(f'cr 0x{cr:08X}', f'cr 0x{cr ^ 0x00400000:08X}'))
r = run([f'{T}/wii_validate', e, t]); check(r.returncode == 1 and 'cr: dolphin' in r.stdout, 'CR mismatch reported')
raw = bytearray(open(o + '.raw', 'rb').read()); raw[RB + 0x123] ^= 0xFF; open(f'{T}/bad.raw', 'wb').write(raw)
t = tampered(lambda s: s.replace(f'mem1 {os.path.basename(o)}.raw', 'mem1 bad.raw'))
open(f'{T}/s.map', 'w').write('80100000 00004000 80100000 4 g_testBuffer\n')
r = run([f'{T}/wii_validate', e, t, '--map', f'{T}/s.map']); print('    ' + r.stdout.strip().replace('\n', '\n    '))
check(r.returncode == 1 and '0x80100123-0x80100124 (1 bytes) in g_testBuffer+0x123' in r.stdout, 'memory mismatch located + symbolized')
t2 = tampered(lambda s: s.replace(f'mem1 {os.path.basename(o)}.raw', 'mem1 bad.raw'), 'ignore 0x80100100 0x80100200\n')
r = run([f'{T}/wii_validate', e, t2]); check(r.returncode == 0, 'ignore range hides it')
t = tampered(lambda s: s, 'bogus 1 2\n'); r = run([f'{T}/wii_validate', e, t]); check(r.returncode == 2 and 'cannot parse' in r.stderr, 'bad snapshot line -> error')
s = open(e).read().replace('pc 0x80004000\n', ''); open(f'{T}/nopc.snap', 'w').write(s)
r = run([f'{T}/wii_validate', f'{T}/nopc.snap', o]); check(r.returncode == 2 and 'needs a pc' in r.stderr, 'missing pc -> error')
s = open(e).read().replace('pc 0x80004000', 'pc 0x80004004'); open(f'{T}/badpc.snap', 'w').write(s)
r = run([f'{T}/wii_validate', f'{T}/badpc.snap', o]); check(r.returncode == 2 and 'no recompiled function' in r.stderr, 'unknown pc -> error')
print(f'validate tests: {OK} passed, {BAD} failed')
shutil.rmtree(T)
sys.exit(1 if BAD else 0)
