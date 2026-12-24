#!/usr/bin/env python3
"""Mock test for upstream_fixes/fix_undecodable.py (WII-PATCH 6): the anchors below are copied verbatim
from hedge-dev/XenonRecomp recompiler.cpp (plus the include line apply_wii_patch.py adds).
Checks: abort without apply_wii_patch, abort + nothing written on a missing anchor, patch, idempotency.
The behaviour of the patched code is tested on the real binary in test_xenon_integration.py."""
import os, shutil, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
OK = BAD = 0
def check(c, m):
    global OK, BAD
    if c: OK += 1
    else: BAD += 1; print('FAIL', m)
def run(cmd): return subprocess.run(cmd, capture_output=True, text=True)
FIX = f'{HERE}/upstream_fixes/fix_undecodable.py'
MOCK = '''#include "pch.h"
#include "recompiler.h"
#include "wii/wii_ps_emit.h" // WII-PATCH
bool Recompiler::Recompile(const Function& fn)
{
    ppc_insn insn;
    while (base < end)
    {
        ppc::Disassemble(data, 4, base, insn);

        if (insn.opcode == nullptr)
        {
            println("\\t// {}", insn.op_str);
#if 1
            if (*data != 0)
                fmt::println("Unable to decode instruction {:X} at {:X}", *data, base);
#endif
        }
        else
        {
        }
    }

    println("}}\\n");

#ifndef XENON_RECOMP_USE_ALIAS
'''
T = tempfile.mkdtemp()
def tree(name, text):
    d = f'{T}/{name}'; os.makedirs(f'{d}/XenonRecomp'); open(f'{d}/XenonRecomp/recompiler.cpp', 'w').write(text); return d
def src(d): return open(f'{d}/XenonRecomp/recompiler.cpp').read()

d = tree('nowii', MOCK.replace('#include "wii/wii_ps_emit.h" // WII-PATCH\n', ''))
r = run([sys.executable, FIX, d]); check(r.returncode == 1 and 'apply_wii_patch.py first' in r.stdout, 'needs apply_wii_patch: ' + r.stdout)
for name, old in (('decode failure', 'println("\\t// {}", insn.op_str);'), ('loop start', 'while (base < end)'), ('function end', '#ifndef XENON_RECOMP_USE_ALIAS')):
    bad = MOCK.replace(old, old.replace(' ', '  ', 1))   # an extra space inside the anchor
    d = tree('bad_' + name.replace(' ', '_'), bad)
    r = run([sys.executable, FIX, d])
    check(r.returncode == 1 and f'ANCHOR NOT FOUND (count 0): {name}' in r.stdout, f'missing anchor "{name}" aborts: ' + r.stdout)
    check(src(d) == bad, f'nothing written when "{name}" is missing')
d = tree('ok', MOCK)
r = run([sys.executable, FIX, d]); s1 = src(d)
check(r.returncode == 0 and 'patched' in r.stdout, 'patch applies: ' + r.stdout)
nb = s1[s1.index('if (insn.opcode == nullptr)'):s1.index('\n        else\n        {\n        }')]
check('wii_emit(wiiRaw, base' in nb and '__builtin_trap()' in nb and 'Unable to decode' not in nb, 'decode-failure branch calls wii_emit, else traps')
check('std::exit(1)' in nb and 'midAsmHooks' in nb, 'mid-asm hook on undecodable word refuses')
check(s1.count('WII-PATCH 6') == 3 and 'size_t wiiZeroWords = 0;' in s1 and 'zero word(s) in {} -> trap' in s1, 'counter + per-function summary')
r = run([sys.executable, FIX, d]); check(r.returncode == 0 and 'already patched' in r.stdout and src(d) == s1, 'second run changes nothing')

# ---- fix_merge3.py (WII-PATCH 4c): anchors copied from recompiler.cpp after fix_merge2.py ----
FIX3 = f'{HERE}/upstream_fixes/fix_merge3.py'
MOCK3 = '''#include "recompiler.h"
#include <unordered_map>
void Recompiler::Analyse()
{
    {   // WII-PATCH 4b: merge functions that were split in the middle (v2)
        fmt::println("WII-PATCH: {} split functions merged, {} kept apart (tail-call targets)", merged, keptTail);
    }
}
bool Recompiler::Recompile(const Function& fn, uint32_t base)
{
    auto printFunctionCall = [&](uint32_t address)
        {
                if (targetSymbol != image.symbols.end())
                {
                }
                else
                {
                    println("\\t// ERROR {:X}", address);
                }
        };
}
'''
d = tree('m3_no4b', MOCK3.replace('WII-PATCH 4b', 'WII-PATCH 4'))
r = run([sys.executable, FIX3, d]); check(r.returncode == 1 and 'fix_merge2.py first' in r.stdout, 'fix_merge3 needs fix_merge2: ' + r.stdout)
for name, old in (('end of WII-PATCH 4b', 'kept apart (tail-call targets)", merged, keptTail);'), ('ERROR in printFunctionCall', 'println("\\t// ERROR {:X}", address);')):
    bad = MOCK3.replace(old, old.replace(' ', '  ', 1))
    check(bad != MOCK3, f'mock anchor "{name}" found in MOCK3')
    d = tree('m3_bad_' + name.replace(' ', '_'), bad)
    r = run([sys.executable, FIX3, d])
    check(r.returncode == 1 and f'ANCHOR NOT FOUND (count 0): {name}' in r.stdout, f'fix_merge3 missing anchor "{name}" aborts: ' + r.stdout)
    check(src(d) == bad, f'fix_merge3 writes nothing when "{name}" is missing')
d = tree('m3_ok', MOCK3)
r = run([sys.executable, FIX3, d]); s3 = src(d)
check(r.returncode == 0 and 'patched' in r.stdout, 'fix_merge3 applies: ' + r.stdout)
a = s3.index('WII-PATCH 4c: merge runs'); b = s3.index('bool Recompiler::Recompile')
check(s3.index('kept apart (tail-call targets)') < a < b, 'run merge block sits after merge v2, inside Analyse')
blk = s3[a:b]
for what in ('callTargets.count(b)', 'cfgStarts.count(b)', 'dataWords.count(b)', 'from outside', 'H - L > 0x8000', 'image.symbols.erase(gs)'):
    check(what in blk, f'run merge checks/does: {what}')
e = s3[s3.index('// ERROR {:X}'):]
check(e.index('__builtin_trap()') < e.index('\n                }'), 'ERROR site emits a trap with the site address')
check('unresolved branch at {:X} -> {:X}, trap' in s3, 'ERROR site is logged')
r = run([sys.executable, FIX3, d]); check(r.returncode == 0 and 'already patched' in r.stdout and src(d) == s3, 'fix_merge3 second run changes nothing')
# ---- fix_entries.py (WII-PATCH 4d): anchors copied from recompiler.cpp after fix_merge3.py ----
FIX4 = f'{HERE}/upstream_fixes/fix_entries.py'
MOCK4 = """#include "recompiler.h"
void Recompiler::Analyse()
{
    {   // WII-PATCH 4b: merge functions that were split in the middle (v2)
    }
    {   // WII-PATCH 4c: merge runs of split functions crossed by a branch into a function's middle
                const size_t j = indexOf(t);
                if (j == SIZE_MAX || functions[j].base == t) continue;    // proper tail call / outside code
                ties.emplace_back(std::min(i, j), std::max(i, j));
    }
}
"""
d = tree('m4_no4c', MOCK4.replace('WII-PATCH 4c', 'WII-PATCH 4'))
r = run([sys.executable, FIX4, d]); check(r.returncode == 1 and 'fix_merge3.py first' in r.stdout, 'fix_entries needs fix_merge3: ' + r.stdout)
for name, old in (('start of WII-PATCH 4b', '{   // WII-PATCH 4b: merge functions'), ('tie in WII-PATCH 4c', 'functions[j].base == t) continue;')):
    bad = MOCK4.replace(old, old.replace(' ', '  ', 1))
    check(bad != MOCK4, f'mock anchor "{name}" found in MOCK4')
    d = tree('m4_bad_' + name.replace(' ', '_'), bad)
    r = run([sys.executable, FIX4, d])
    check(r.returncode == 1 and f'ANCHOR NOT FOUND (count 0): {name}' in r.stdout, f'fix_entries missing anchor "{name}" aborts: ' + r.stdout)
    check(src(d) == bad, f'fix_entries writes nothing when "{name}" is missing')
d = tree('m4_ok', MOCK4)
r = run([sys.executable, FIX4, d]); s4 = src(d)
check(r.returncode == 0 and 'patched' in r.stdout, 'fix_entries applies: ' + r.stdout)
a = s4.index('WII-PATCH 4d: a bl target'); b = s4.index('WII-PATCH 4b: merge functions')
check(a < b, 'entry split block runs before merge v2')
blk = s4[a:b]
for what in ('(w >> 26) == 18 && (w & 1)', 'secOf(t) != sec', '0x4E800020u', '0x4E800420u', '0x4C000064u', 'functions.insert(it + 1, Function(t, tailSize))',
             'image.symbols.emplace(fmt::format("sub_{:X}", t)', 'falls through'):
    check(what in blk, f'entry split checks/does: {what}')
t4 = s4[s4.index('functions[j].base == t) continue;'):]
check(t4.index('!= sec) continue; // WII-PATCH 4d') < t4.index('ties.emplace_back'), 'cross-section branch never ties a run')
check(s4.startswith('#include <set>'), '<set> included')
r = run([sys.executable, FIX4, d]); check(r.returncode == 0 and 'already patched' in r.stdout and src(d) == s4, 'fix_entries second run changes nothing')
# ---- fix_tailcall.py (WII-PATCH 4e): anchors copied from recompiler.cpp after fix_entries.py ----
FIX5 = f'{HERE}/upstream_fixes/fix_tailcall.py'
MOCK5 = """#include "recompiler.h"
void Recompiler::Analyse()
{
    {   // WII-PATCH 4d: a bl target, or a b/bc target reached from another section, is a function start
        std::set<size_t> entries;
        for (;;)
        {
                const bool call = (w >> 26) == 18 && (w & 1);
                if (call || (!(w & 1) && secOf(t) != sec)) entries.insert(t);
        }
        for (const size_t t : entries)
        {
            if (t <= it->base || t >= it->base + it->size) continue;  // already a start, or in no function
            const auto ps = secOf(t - 4);
        }
    }
}
"""
d = tree('m5_no4d', MOCK5.replace('WII-PATCH 4d', 'WII-PATCH 4'))
r = run([sys.executable, FIX5, d]); check(r.returncode == 1 and 'fix_entries.py first' in r.stdout, 'fix_tailcall needs fix_entries: ' + r.stdout)
for name, old in (('entries set in WII-PATCH 4d', 'std::set<size_t> entries;'),
                  ('entry collection in WII-PATCH 4d', 'secOf(t) != sec)) entries.insert(t);'),
                  ('split loop in WII-PATCH 4d', 'if (t <= it->base || t >= it->base + it->size) continue;')):
    bad = MOCK5.replace(old, old.replace(' ', '  ', 1))
    check(bad != MOCK5, f'mock anchor "{name}" found in MOCK5')
    d = tree('m5_bad_' + name.replace(' ', '_'), bad)
    r = run([sys.executable, FIX5, d])
    check(r.returncode == 1 and f'ANCHOR NOT FOUND (count 0): {name}' in r.stdout, f'fix_tailcall missing anchor "{name}" aborts: ' + r.stdout)
    check(src(d) == bad, f'fix_tailcall writes nothing when "{name}" is missing')
d = tree('m5_ok', MOCK5)
r = run([sys.executable, FIX5, d]); s5 = src(d)
check(r.returncode == 0 and 'patched' in r.stdout, 'fix_tailcall applies: ' + r.stdout)
for what in ('(x >> 16) == 0x9421', '(int16_t)(x & 0xFFFF) < 0', '(w >> 26) == 18 && !(w & 1) && isFramePrologue(t)',
             'tailSrc.emplace(t, a)', 'strongEntries.insert(t)', 'r.first->second < it->base || r.first->second >= it->base + it->size'):
    check(what in s5, f'tail-call entry checks/does: {what}')
c = s5.index('entries.insert(t); strongEntries.insert(t); }'); e = s5.index('isFramePrologue(t)) {')
check(c < e and 'else if' in s5[c:e], 'bl / cross-section entries keep priority (prologue rule is the else branch)')
l = s5[s5.index('if (t <= it->base'):]
check(l.index('if (!outside) continue;') < l.index('const auto ps = secOf(t - 4);'), 'outside check runs before the split (and before the fall-through rule)')
check(s5.startswith('#include <map>'), '<map> included')
r = run([sys.executable, FIX5, d]); check(r.returncode == 0 and 'already patched' in r.stdout and src(d) == s5, 'fix_tailcall second run changes nothing')
# ---- fix_gpr32.py (WII-PATCH 4f): anchors copied from ppc_context.h / recompiler.cpp ----
FIX6 = f'{HERE}/upstream_fixes/fix_gpr32.py'
MOCK6H = """// WII-PATCH: Wii runtime overrides
union PPCRegister
{
    int8_t s8;
    uint8_t u8;
    int16_t s16;
    uint16_t u16;
    int32_t s32;
    uint32_t u32;
    int64_t s64;
    uint64_t u64;
    float f32;
    double f64;
};
struct alignas(0x40) PPCContext
{
#ifndef PPC_CONFIG_SKIP_LR
    uint64_t lr;
#endif
};
"""
MOCK6R = """    case PPC_INST_RLWINM:
        println("\\t{}.u64 = __builtin_rotateleft64({}.u32 | ({}.u64 << 32), {}) & 0x{:X};", r(insn.operands[0]), r(insn.operands[1]), r(insn.operands[1]), insn.operands[2], ComputeMask(insn.operands[3] + 32, insn.operands[4] + 32));
        if (strchr(insn.opcode->name, '.'))
"""
def tree6(name, h, r_):
    d = tree(name, r_); os.makedirs(f'{d}/XenonUtils'); open(f'{d}/XenonUtils/ppc_context.h', 'w').write(h); return d
def hdr(d): return open(f'{d}/XenonUtils/ppc_context.h').read()
d = tree6('m6_nowii', MOCK6H.replace('// WII-PATCH: Wii runtime overrides\n', ''), MOCK6R)
r = run([sys.executable, FIX6, d]); check(r.returncode == 1 and 'apply_wii_patch.py first' in r.stdout, 'fix_gpr32 needs apply_wii_patch: ' + r.stdout)
for name, inh, old in (('PPCRegister 64-bit members', True, '    double f64;'), ('PPCContext lr', True, 'uint64_t lr;'), ('rlwinm emitter', False, '__builtin_rotateleft64({}.u32 | ({}.u64 << 32)')):
    bh = MOCK6H.replace(old, old.replace(' ', '  ', 1)) if inh else MOCK6H
    br = MOCK6R if inh else MOCK6R.replace(old, old.replace(' ', '  ', 1))
    check(bh != MOCK6H or br != MOCK6R, f'mock anchor "{name}" found')
    d = tree6('m6_bad_' + name.replace(' ', '_'), bh, br)
    r = run([sys.executable, FIX6, d])
    check(r.returncode == 1 and f'ANCHOR NOT FOUND (count 0): {name}' in r.stdout, f'fix_gpr32 missing anchor "{name}" aborts: ' + r.stdout)
    check(hdr(d) == bh and src(d) == br, f'fix_gpr32 writes nothing when "{name}" is missing')
d = tree6('m6_ok', MOCK6H, MOCK6R)
r = run([sys.executable, FIX6, d]); h6, r6 = hdr(d), src(d)
check(r.returncode == 0 and 'patched' in r.stdout, 'fix_gpr32 applies: ' + r.stdout)
check('uint32_t s64;' in h6 and 'uint32_t u64;' in h6 and 'int64_t' not in h6 and 'double f64' not in h6, 'GPR storage is 32-bit unsigned, no f64')
check('uint32_t lr;' in h6 and 'uint64_t lr' not in h6, 'lr is 32-bit')
check('__builtin_rotateleft32({}.u32, {}) & 0x{:X};' in r6 and '(uint32_t)ComputeMask(insn.operands[3] + 32, insn.operands[4] + 32)' in r6 and 'rotateleft64' not in r6, 'rlwinm emits rotl32 with a 32-bit mask')
check("if (strchr(insn.opcode->name, '.'))" in r6, 'record-form handling after rlwinm kept')
r = run([sys.executable, FIX6, d]); check(r.returncode == 0 and 'already patched' in r.stdout and hdr(d) == h6 and src(d) == r6, 'fix_gpr32 second run changes nothing')
d = tree6('m6_half', h6, MOCK6R)
r = run([sys.executable, FIX6, d]); check(r.returncode == 1 and 'half patched' in r.stdout and src(d) == MOCK6R, 'half-patched tree refused, nothing written')
# ---- fix_div.py (WII-PATCH 4g): anchors copied verbatim from recompiler.cpp ----
FIX7 = f'{HERE}/upstream_fixes/fix_div.py'
MOCK7 = """// WII-PATCH
    case PPC_INST_DIVW:
        println("\\t{}.s32 = {}.s32 / {}.s32;", r(insn.operands[0]), r(insn.operands[1]), r(insn.operands[2]));
        if (strchr(insn.opcode->name, '.'))
            println("\\t{}.compare<int32_t>({}.s32, 0, {});", cr(0), r(insn.operands[0]), xer());
        break;

    case PPC_INST_DIVWU:
        println("\\t{}.u32 = {}.u32 / {}.u32;", r(insn.operands[0]), r(insn.operands[1]), r(insn.operands[2]));
        if (strchr(insn.opcode->name, '.'))
            println("\\t{}.compare<int32_t>({}.s32, 0, {});", cr(0), r(insn.operands[0]), xer());
        break;
"""
d = tree('m7_nowii', MOCK7.replace('// WII-PATCH\n', ''))
r = run([sys.executable, FIX7, d]); check(r.returncode == 1 and 'apply_wii_patch.py first' in r.stdout, 'fix_div needs apply_wii_patch: ' + r.stdout)
for name, old in (('divw emitter', '{}.s32 = {}.s32 / {}.s32;'), ('divwu emitter', '{}.u32 = {}.u32 / {}.u32;')):
    bad = MOCK7.replace(old, old.replace(' ', '  ', 1)); check(bad != MOCK7, f'mock anchor "{name}" found')
    d = tree('m7_bad_' + name.replace(' ', '_'), bad)
    r = run([sys.executable, FIX7, d])
    check(r.returncode == 1 and f'ANCHOR NOT FOUND (count 0): {name}' in r.stdout and src(d) == bad, f'fix_div missing anchor "{name}" aborts, writes nothing: ' + r.stdout)
d = tree('m7_ok', MOCK7)
r = run([sys.executable, FIX7, d]); s7 = src(d)
check(r.returncode == 0 and 'patched' in r.stdout, 'fix_div applies: ' + r.stdout)
check(s7.count("if (strchr(insn.opcode->name, '.'))") == 2 and ' / {}.s32;' not in s7 and ' / {}.u32;' not in s7, 'record forms kept, plain divisions gone')
r = run([sys.executable, FIX7, d]); check(r.returncode == 0 and 'already patched' in r.stdout and src(d) == s7, 'fix_div second run changes nothing')
# behaviour: turn the two emitted fmt strings into C++ (operands r3 / r4 / r5 with rD aliasing rA or rB), compile, run
import re
fmts = re.findall(r'println\("\\t(\{\{ const u?int32_t a_.*?\}\})",', s7)
check(len(fmts) == 2, 'two division fmt strings found')
if len(fmts) == 2 and shutil.which('g++'):
    def emit(f, d_, a_, b_): return f.replace('{{', '\x01').replace('}}', '\x02').replace('{}', a_, 1).replace('{}', b_, 1).replace('{}', d_, 1).replace('\x01', '{').replace('\x02', '}')
    prog = '#include <cstdint>\n#include <cstdio>\nunion R { int32_t s32; uint32_t u32; };\n'
    cases = []   # (signed?, a, b, expected u32)
    for a, b, e in ((7, 2, 3), (-7, 2, 0xFFFFFFFD), (5, 0, 0), (-5, 0, 0xFFFFFFFF), (0, 0, 0), (-0x80000000, -1, 0xFFFFFFFF), (-0x80000000, 1, 0x80000000)):
        cases.append((1, a & 0xFFFFFFFF, b & 0xFFFFFFFF, e))
    for a, b, e in ((7, 2, 3), (0xFFFFFFFF, 2, 0x7FFFFFFF), (5, 0, 0), (0xFFFFFFFF, 0, 0)):
        cases.append((0, a, b, e))
    body = 'int main() { R r3, r4, r5; int bad = 0;\n'
    for i, (sg, a, b, e) in enumerate(cases):
        f = fmts[0] if sg else fmts[1]
        for d_, an, bn in (('r5', 'r3', 'r4'), ('r3', 'r3', 'r4'), ('r4', 'r3', 'r4')):   # rD fresh, = rA, = rB
            body += f'r3.u32 = {a}u; r4.u32 = {b}u; r5.u32 = 0x55555555u; ' + emit(f, d_, an, bn) + \
                    f' if ({d_}.u32 != {e}u) {{ printf("case {i} rD={d_}: %08X\\n", {d_}.u32); bad++; }}\n'
    body += 'return bad; }\n'
    open(f'{T}/div.cpp', 'w').write(prog + body)
    r = run(['g++', '-std=c++17', '-O2', '-Wall', '-o', f'{T}/div', f'{T}/div.cpp'])
    check(r.returncode == 0, 'emitted division code compiles: ' + r.stderr[:300])
    if r.returncode == 0:
        r = run([f'{T}/div']); check(r.returncode == 0, 'emitted divw/divwu results (incl. / 0, INT_MIN / -1, rD = rA / rB): ' + r.stdout)
# ---- fix_rdtsc_arm.py (WII-PATCH 4h): anchor copied verbatim from XenonUtils/ppc_context.h ----
FIX8 = f'{HERE}/upstream_fixes/fix_rdtsc_arm.py'
MOCK8 = '''#ifndef PPC_CONTEXT_H_INCLUDED
#define PPC_CONTEXT_H_INCLUDED
#include <cstdint>
#if defined(__clang__) // WII-PATCH
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
inline uint64_t __rdtsc()
{
    uint64_t ret;
    asm volatile("mrs %0, cntvct_el0\\n\\t"
                 : "=r"(ret)::"memory");
    return ret;
}
#elif !defined(__x86_64__) && !defined(_M_X64)
#   error "Missing implementation for __rdtsc()"
#endif

#endif
'''
def tree8(name, h):
    d = f'{T}/{name}'; os.makedirs(f'{d}/XenonUtils'); open(f'{d}/XenonUtils/ppc_context.h', 'w').write(h); return d
d = tree8('m8_nowii', MOCK8.replace(' // WII-PATCH', ''))
r = run([sys.executable, FIX8, d]); check(r.returncode == 1 and 'apply_wii_patch.py first' in r.stdout, 'fix_rdtsc_arm needs apply_wii_patch: ' + r.stdout)
bad = MOCK8.replace('#   error "Missing', '#  error "Missing'); check(bad != MOCK8, 'mock anchor "rdtsc fallback" found')
d = tree8('m8_bad', bad)
r = run([sys.executable, FIX8, d])
check(r.returncode == 1 and 'ANCHOR NOT FOUND (count 0): rdtsc fallback' in r.stdout and hdr(d) == bad, 'fix_rdtsc_arm missing anchor aborts, writes nothing: ' + r.stdout)
d = tree8('m8_ok', MOCK8)
r = run([sys.executable, FIX8, d]); h8 = hdr(d)
check(r.returncode == 0 and 'patched' in r.stdout, 'fix_rdtsc_arm applies: ' + r.stdout)
check(h8.find('defined(__3DS__)') != -1 and h8.find('defined(__3DS__)') < h8.find('#   error') and 'cntvct_el0' in h8, '3DS branch before the #error, AArch64 branch kept')
r = run([sys.executable, FIX8, d]); check(r.returncode == 0 and 'already patched' in r.stdout and hdr(d) == h8, 'fix_rdtsc_arm second run changes nothing')
# behaviour: the patched header compiles + links against the real libctru with devkitARM (-D__3DS__), and a
# 32-bit ARM build WITHOUT __3DS__ still stops at upstream's #error (the branch is 3DS only)
dkp = os.environ.get('DEVKITPRO') or os.path.expanduser('~/devkitpro'); dka = os.environ.get('DEVKITARM') or os.path.join(dkp, 'devkitARM')   # devkit_env.sh defaults
gxx = dka and os.path.join(dka, 'bin', 'arm-none-eabi-g++')
if gxx and os.path.exists(gxx) and dkp:
    open(f'{d}/t.cpp', 'w').write('#include <3ds.h>\n#include "ppc_context.h"\nint main() { uint64_t a = __rdtsc(), b = __rdtsc(); return b < a; }\n')
    base = [gxx, '-march=armv6k', '-mtune=mpcore', '-mfloat-abi=hard', '-mtp=soft', '-std=c++20', '-O2',
            '-I', f'{d}/XenonUtils', '-I', f'{dkp}/libctru/include']
    r = run(base + ['-D__3DS__', '-specs=3dsx.specs', f'{d}/t.cpp', '-L', f'{dkp}/libctru/lib', '-lctru', '-o', f'{d}/t.elf'])
    check(r.returncode == 0, 'patched header + <3ds.h> compile and link with libctru (devkitARM): ' + r.stderr[:400])
    if r.returncode == 0:
        r = run([os.path.join(dka, 'bin', 'arm-none-eabi-objdump'), '-d', f'{d}/t.elf'])
        check('svc\t0x00000028' in r.stdout, 'linked 3DS binary contains svc 0x28 (svcGetSystemTick)')
    open(f'{d}/u.cpp', 'w').write('#include "ppc_context.h"\nint main() { return 0; }\n')
    r = run(base + ['-c', f'{d}/u.cpp', '-o', f'{d}/u.o'])
    check(r.returncode != 0 and 'Missing implementation for __rdtsc' in r.stderr, 'ARM without __3DS__ still hits the #error')
else:
    print('NOTE: DEVKITARM/DEVKITPRO not set: fix_rdtsc_arm compile check skipped (. ./devkit_env.sh)')
# ---- fix_pointers.py (WII-PATCH 4i): anchor copied from recompiler.cpp after fix_merge3.py ----
FIX9 = f'{HERE}/upstream_fixes/fix_pointers.py'
MOCK9 = """#include "recompiler.h"
void Recompiler::Analyse()
{
    {   // WII-PATCH 4c: merge runs of split functions crossed by a branch into a function's middle
        fmt::println("WII-PATCH: {} runs merged ({} functions absorbed), {} kept apart", accepted.size(), absorbed, rejected);
    }
}
"""
d = tree('m9_no4c', MOCK9.replace('WII-PATCH 4c', 'WII-PATCH 4'))
r = run([sys.executable, FIX9, d]); check(r.returncode == 1 and 'fix_merge3.py first' in r.stdout, 'fix_pointers needs fix_merge3: ' + r.stdout)
bad = MOCK9.replace('kept apart", accepted', 'kept apart",  accepted'); d = tree('m9_bad', bad)
r = run([sys.executable, FIX9, d]); check(r.returncode == 1 and 'ANCHOR NOT FOUND (count 0): end of WII-PATCH 4c' in r.stdout and src(d) == bad, 'fix_pointers aborts without its anchor, writes nothing: ' + r.stdout)
bad = MOCK9 + MOCK9; d = tree('m9_twice', bad)
r = run([sys.executable, FIX9, d]); check(r.returncode == 1 and 'count 2' in r.stdout and src(d) == bad, 'fix_pointers aborts when the anchor is there twice: ' + r.stdout)
d = tree('m9_ok', MOCK9); r = run([sys.executable, FIX9, d]); s9 = src(d)
check(r.returncode == 0 and 'patched' in r.stdout, 'fix_pointers applies: ' + r.stdout)
check(s9.index('runs merged (') < s9.index('WII-PATCH 4i') and s9.startswith('#include <set>') and s9.count('{') == s9.count('}'), 'fix_pointers: runs after the merges, <set> included, braces balanced')
r = run([sys.executable, FIX9, d]); check(r.returncode == 0 and 'already patched' in r.stdout and src(d) == s9, 'fix_pointers second run changes nothing')
print(f'upstream fix tests: {OK} passed, {BAD} failed')
shutil.rmtree(T)
sys.exit(1 if BAD else 0)
