#!/usr/bin/env python3
"""Patch a pristine mock checkout, then compile + run the patched pieces."""
import os, shutil, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
OK = BAD = 0
def check(c, m):
    global OK, BAD
    if c: OK += 1
    else: BAD += 1; print('FAIL', m)
def run(cmd, **kw): return subprocess.run(cmd, capture_output=True, text=True, **kw)
T = tempfile.mkdtemp()
pristine = os.path.join(T, 'pristine'); run([sys.executable, f'{HERE}/make_mock_xr.py', pristine])
mock = os.path.join(T, 'mock'); shutil.copytree(pristine, mock)

# 1. a broken anchor aborts and writes nothing
bad = os.path.join(T, 'bad'); shutil.copytree(pristine, bad)
p = f'{bad}/XenonRecomp/recompiler.cpp'; s = open(p).read(); open(p, 'w').write(s.replace('int id = insn.opcode->id;', 'int id = insn.opcode->identifier;'))
r = run([sys.executable, f'{HERE}/apply_wii_patch.py', bad])
check(r.returncode != 0 and 'ANCHOR NOT FOUND' in r.stdout and 'hook wii_emit' in r.stdout, 'broken anchor reported: ' + r.stdout[-200:])
check(open(f'{bad}/XenonUtils/ppc_context.h').read() == open(f'{pristine}/XenonUtils/ppc_context.h').read(), 'nothing written on failure')
check(not os.path.exists(f'{bad}/XenonUtils/wii'), 'no files copied on failure')

# 2. real patch + idempotency
r = run([sys.executable, f'{HERE}/apply_wii_patch.py', mock]); check(r.returncode == 0, 'patch: ' + r.stdout)
once = os.path.join(T, 'once'); shutil.copytree(mock, once)
r = run([sys.executable, f'{HERE}/apply_wii_patch.py', mock]); check(r.returncode == 0 and r.stdout.count('already patched') == 5, 'second run skips')
check(run(['diff', '-r', once, mock]).returncode == 0, 'second run changes nothing')
ctx = open(f'{mock}/XenonUtils/ppc_context.h').read()
check(ctx.count('WiiPS f') == 32 and 'PPCRegister f' not in ctx, 'all 32 FPRs converted')
check('uint32_t gqr[8]' in ctx and '#elif defined(__arm__)' in ctx, 'gqr + ARM32 FPSCR present')
cm = open(f'{mock}/XenonRecomp/CMakeLists.txt').read()
check('"wii/wii_ps_emit.cpp"' in cm and 'SKIP_PRECOMPILE_HEADERS' in cm, 'CMake sources added')

# 3. patched ppc_context.h compiles with the emitted code and runs the 300 reference programs
harness = open(f'{HERE}/test_wii_emit.cpp').read()
start = harness.index('struct Reg {'); end = harness.index('#include "progs_gen.inc"')
regs = ', '.join(f'&PPCContext::r{i}' for i in range(32)); fprs = ', '.join(f'&PPCContext::f{i}' for i in range(32)); crs = ', '.join(f'&PPCContext::cr{i}' for i in range(8))
harness = harness[:start] + f'''#define PPC_CONFIG_H_INCLUDED
#include <ppc_context.h>
typedef PPCContext Ctx;
static PPCRegister PPCContext::* const kR[32] = {{ {regs} }};
static WiiPS PPCContext::* const kF[32] = {{ {fprs} }};
static PPCCRRegister PPCContext::* const kC[8] = {{ {crs} }};
static PPCRegister* R(Ctx& c, int i) {{ return &(c.*kR[i]); }}
static WiiPS* F(Ctx& c, int i) {{ return &(c.*kF[i]); }}
static PPCCRRegister* C(Ctx& c, int i) {{ return &(c.*kC[i]); }}
''' + harness[end:]
harness = harness.replace('#include "progs_gen.inc"', '#include "progs_gen.inc"\nstatic_assert(sizeof(WiiPS) == 16, "fpr");')
harness = harness.replace('    printf("emit end-to-end:', '''    {   // the macros generated Xenon code uses now go through the Wii memory map
        uint8_t* base = nullptr; (void)base;
        PPC_STORE_U32(0x80001000u, 0xCAFEF00Du);
        if (PPC_LOAD_U32(0x80001000u) != 0xCAFEF00Du || m1[0x1000] != 0xCA) { printf("macro override FAILED\\n"); fails++; }
        else printf("PPC_LOAD/STORE macros -> wii_mem: ok\\n");
    }
    printf("emit end-to-end:''')
open(f'{T}/patched_ctx_test.cpp', 'w').write(harness)
for f in ('progs_gen.inc', 'progs.bin', 'mem.bin'): shutil.copy(f'{HERE}/{f}', T)
r = run(['g++', '-std=c++17', '-O2', '-w', f'-I{mock}/XenonUtils', f'-I{mock}/XenonUtils/wii', f'-I{mock}', f'-I{T}', '-x', 'c', f'{mock}/XenonUtils/wii/wii_mem.c',
         f'{mock}/XenonUtils/wii/wii_hle.c', '-x', 'c++', f'{T}/patched_ctx_test.cpp', '-lm', '-o', f'{T}/pct'])
check(r.returncode == 0, 'patched context compiles: ' + r.stderr[:1500])
if r.returncode == 0:
    r = run([f'{T}/pct'], cwd=T); print('   ', r.stdout.strip().replace('\n', '\n    '))
    check(r.returncode == 0 and '0 failed' in r.stdout and 'macros -> wii_mem: ok' in r.stdout, 'programs pass on the patched PPCContext')
# GCC path (no __builtin_assume) and the ARM32 FPSCR branch at least parse
src = '#define PPC_CONFIG_H_INCLUDED\n#include <ppc_context.h>\nPPC_FUNC(sub_test) { PPC_FUNC_PROLOGUE(); ctx.gqr[0] = ctx.f1.u32; }\nint main(){}\n'
open(f'{T}/g.cpp', 'w').write(src)
r = run(['g++', '-std=c++17', '-fsyntax-only', f'-I{mock}/XenonUtils', f'-I{mock}', f'{T}/g.cpp']); check(r.returncode == 0, 'gcc prologue: ' + r.stderr[:800])
arm = ctx[ctx.index('#elif defined(__arm__)'):]; arm = arm[arm.index('\n') + 1:arm.index('#else')]
open(f'{T}/arm.cpp', 'w').write('#include <cstddef>\n#include <cstdint>\nstruct FPSCR {\n uint32_t csr;\n' + arm + '};\n'
    'int main() { FPSCR f{}; return (int)f.GuestToHost[1] + (int)FPSCR::RoundMask; }\n')
r = run(['g++', '-std=c++17', '-fsyntax-only', f'{T}/arm.cpp'])
check(r.returncode == 0 and 'vmrs %0, fpscr' in arm and 'vmsr fpscr, %0' in arm, 'ARM32 FPSCR branch parses: ' + r.stderr[:800])

# 4. patched recompiler.cpp + config compile and route instructions correctly
test = r'''
#include "pch.h"
#include "recompiler.h"
#include <cstdio>
int main(int argc, char** argv)
{
    Recompiler rc;
    rc.config.directoryPath = argv[1]; rc.config.filePath = "main.dol"; g_toml_values["wii_modules_path"] = "modules.toml";
    if (!rc.LoadConfig("cfg.toml")) { puts("LoadConfig failed"); return 1; }
    for (auto& s : rc.image.sections) printf("section %s 0x%zX 0x%X %s\n", s.name.c_str(), s.base, s.size, s.flags == SectionFlags_Code ? "code" : "data");
    rc.Analyse();
    printf("analyse ok, %zu pdata functions\n", rc.functions.size());
    const uint32_t words[] = { __builtin_bswap32(0x10221A2Au), __builtin_bswap32(0x38600010u), __builtin_bswap32(0x10000002u), __builtin_bswap32(0xBF61FFE8u) };
    int x = 0; rc.insn.opcode = reinterpret_cast<decltype(rc.insn.opcode)>(&x);
    rc.config.midAsmHooks[0x80004008u].afterInstruction = true;
    for (int i = 0; i < 4; i++) rc.Recompile(0x80004000u + 4 * i, &words[i]);
    x = 1; rc.Recompile(0x80004010u, &words[1]);
    fputs(rc.out.c_str(), stdout);
}
'''
open(f'{T}/rc_test.cpp', 'w').write(test)
X = f'{mock}/XenonRecomp'
r = run(['g++', '-std=c++20', '-O1', '-w', f'-I{X}', f'-I{mock}/XenonUtils', '-include', f'{X}/pch.h',
         f'{X}/recompiler.cpp', f'{X}/recompiler_config.cpp', f'{X}/wii/wii_ps_emit.cpp', f'{X}/wii/dol_image.cpp', f'{T}/rc_test.cpp',
         '-x', 'c++', f'{X}/wii/wii_dol.c', f'{X}/wii/wii_mem.c', '-o', f'{T}/rct'])
check(r.returncode == 0, 'patched recompiler compiles: ' + r.stderr[:2000])
if r.returncode == 0:
    # a DOL + prelinked module from the analyser test fixtures
    d = f'{T}/fix'; os.makedirs(d)
    import struct
    text = bytes(0x100); data = bytes(0x40)
    off = [0]*18; addr = [0]*18; size = [0]*18
    off[0], addr[0], size[0] = 0x100, 0x80004000, len(text); off[7], addr[7], size[7] = 0x200, 0x80300000, len(data)
    hdr = struct.pack('>18I18I18I', *off, *addr, *size) + struct.pack('>III', 0x80400000, 0x100, 0x80004000)
    open(f'{d}/main.dol', 'wb').write(hdr.ljust(0x100, b'\0') + text + data)
    open(f'{d}/1.linked.bin', 'wb').write(bytes(0x400))
    open(f'{d}/modules.toml', 'w').write('[[module]]\nid = 1\nimage = "1.linked.bin"\nload_address = 0x80800000\n'
        '[[module.section]]\nindex = 1\naddress = 0x80800100\nsize = 0x200\nkind = "code"\n'
        '[[module.section]]\nindex = 2\naddress = 0x80800300\nsize = 0x100\nkind = "data"\n'
        '[[module.section]]\nindex = 3\naddress = 0x80A00000\nsize = 0x80\nkind = "bss"\n')
    r = run([f'{T}/rct', d + '/']); out = r.stdout; print('   ', out.strip().replace('\n', '\n    '))
    check('section .text0 0x80004000 0x100 code' in out and 'section .data0 0x80300000 0x40 data' in out, 'DOL sections mapped')
    check('section .rel1.text1 0x80800100 0x200 code' in out and 'section .rel1.data2 0x80800300 0x100 data' in out, 'REL sections mapped')
    check('bss' not in out.split('analyse ok')[0].replace('kind', ''), 'bss not mapped')
    check('analyse ok, 0 pdata' in out, 'no .pdata is fine')
    check('wii_ps_add(&ctx.f1, &ctx.f2, &ctx.f3);' in out, 'ps_add routed to wii_emit')
    check('// xenon path 0x38600010' in out, 'addi left to XenonRecomp')
    check('WARNING: unknown Broadway instruction 0x10000002' in out and '__builtin_trap' in out, 'unknown opcode-4 warns + traps')
    check('stmw r27, -24(r1)' in out and 'MIDASM_AFTER' in out, 'stmw routed + after-instruction mid-asm hook kept')
    check('switch (ctx.r3.u32) {' in out, 'jump table switches on .u32')
print(f'patch tests: {OK} passed, {BAD} failed')
shutil.rmtree(T)
sys.exit(1 if BAD else 0)
