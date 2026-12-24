#!/usr/bin/env python3
"""Mock test for tools/hot_inline.py: only listed functions switch, all access kinds, idempotent, a shorter list
reverts, missing function writes nothing, --check, and the real ppc/ is in the state hot_functions.txt says."""
import os, shutil, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, 'tools', 'hot_inline.py')
T = os.path.join(HERE, 'build', 'hot_inline_mock')
OK = BAD = 0
def check(c, m):
    global OK, BAD
    if c: OK += 1
    else: BAD += 1; print('FAIL', m)
def run(*a):
    r = subprocess.run([sys.executable, TOOL, *a], capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr

BODY = '''PPC_FUNC_IMPL(__imp__sub_{a}) {{
	ctx.r3.u64 = PPC_LOAD_U32(ctx.r4.u32 + 8);
	PPC_STORE_U8(ctx.r1.u32 + 4, ctx.r5.u8);
	ctx.f1.f64 = wii_bits_f64(wii_single_to_double_bits(wii_load_u32(ea)));
	wii_store_u32(ea, 1); PPC_STORE_U64(ea, 2); ctx.r6.u64 = PPC_LOAD_U16(ea) + PPC_LOAD_U8(ea) + PPC_LOAD_U64(ea);
	{{ uint32_t ea = ctx.r1.u32 + (40); wii_psq_load(&ctx.f31, ea, 0, ctx.gqr[0]); wii_psq_store(&ctx.f31, ea, 0, ctx.gqr[0]); }}
	// PPC_LOAD_U32( in a comment of sub_{a}
}}
'''
shutil.rmtree(T, ignore_errors=True); os.makedirs(T + '/ppc')
src1 = '#include "ppc_recomp_shared.h"\n\n' + BODY.format(a='80001000') + '\n' + BODY.format(a='80002000') + '\nint other() { return PPC_LOAD_U32(0); }\n'
src2 = BODY.format(a='80003000')
open(T + '/ppc/ppc_recomp.0.cpp', 'w').write(src1)
open(T + '/ppc/ppc_recomp.1.cpp', 'w').write(src2)
open(T + '/ppc/ppc_func_mapping.cpp', 'w').write('{ 0x80001000, sub_80001000 },\n')
open(T + '/list', 'w').write('# hot\n80001000 120\n80003000\n')

def fn(path, a):
    s = open(path).read(); i = s.index(f'__imp__sub_{a})'); return s[i:s.index('\n}\n', i)]

r, out = run(T + '/ppc', T + '/list')
check(r == 0 and '2 functions inline (24 memory access sites)' in out and '2 of 3 files' in out, f'first run: {out}')
f1 = fn(T + '/ppc/ppc_recomp.0.cpp', '80001000')
for w in ('PPC_LOAD_U32_INL(', 'PPC_STORE_U8_INL(', 'wii_load_u32_hot(', 'wii_store_u32_hot(', 'wii_single_to_double_bits_hot(', 'PPC_STORE_U64_INL(',
          'PPC_LOAD_U16_INL(', 'PPC_LOAD_U8_INL(', 'PPC_LOAD_U64_INL(', 'wii_psq_load_inl(', 'wii_psq_store_inl('):
    check(w in f1, f'listed function has {w}')
check('PPC_LOAD_U32(ctx' not in f1 and 'wii_load_u32(ea' not in f1, 'listed function: no plain access left')
check(fn(T + '/ppc/ppc_recomp.0.cpp', '80002000') == BODY.format(a='80002000')[BODY.index('__imp__'):].rsplit('\n}', 1)[0],
      'unlisted function unchanged')
check('int other() { return PPC_LOAD_U32(0); }' in open(T + '/ppc/ppc_recomp.0.cpp').read(), 'code outside function bodies unchanged')
check('wii_psq_load_inl(' in fn(T + '/ppc/ppc_recomp.1.cpp', '80003000'), 'second file converted')
snap = {f: open(T + '/ppc/' + f).read() for f in os.listdir(T + '/ppc')}
r, out = run(T + '/ppc', T + '/list')
check(r == 0 and '0 of 3 files' in out and snap == {f: open(T + '/ppc/' + f).read() for f in os.listdir(T + '/ppc')}, f'idempotent: {out}')
r, out = run(T + '/ppc', T + '/list', '--check')
check(r == 0, f'--check clean: {out}')
open(T + '/list', 'w').write('80003000\n')                       # 80001000 dropped: reverts to plain
r, out = run(T + '/ppc', T + '/list', '--check')
check(r == 1 and '1 files would change' in out, f'--check sees the change: {out}')
check(open(T + '/ppc/ppc_recomp.0.cpp').read() == snap['ppc_recomp.0.cpp'], '--check writes nothing')
r, out = run(T + '/ppc', T + '/list')
check(r == 0 and open(T + '/ppc/ppc_recomp.0.cpp').read() == src1, f'shorter list reverts to the original text: {out}')
open(T + '/list', 'w').write('80003000\n80009999\n')
before = {f: open(T + '/ppc/' + f).read() for f in os.listdir(T + '/ppc')}
r, out = run(T + '/ppc', T + '/list')
check(r == 1 and 'sub_80009999' in out and before == {f: open(T + '/ppc/' + f).read() for f in os.listdir(T + '/ppc')},
      f'missing function: exit 1, nothing written: {out}')
open(T + '/list', 'w').write('8000100\n')
r, out = run(T + '/ppc', T + '/list')
check(r != 0 and 'not a guest address' in out, f'bad list line refused: {out}')

# the real tree: ppc/ is exactly what hot_functions.txt says (catches a regeneration without the tool)
if os.path.isdir(os.path.join(HERE, 'ppc')) and os.path.exists(os.path.join(HERE, 'hot_functions.txt')):
    r, out = run(os.path.join(HERE, 'ppc'), os.path.join(HERE, 'hot_functions.txt'), '--check')
    check(r == 0, f'ppc/ matches hot_functions.txt (run tools/hot_inline.py ppc hot_functions.txt): {out.strip()}')
print(f'hot_inline: {OK} passed, {BAD} failed')
sys.exit(1 if BAD else 0)
