#!/usr/bin/env python3
"""tools/ppc_opt.py on made-up functions: the same results as the code it starts from.
A program of random functions that keep to the PowerPC calling convention (parameters r3.. f1.., results r3 / f1, r14-r31 f14-f31 kept, stack
frames, local arrays handed on, calls through pointers and to a hook of the runtime, variables without a value on a way that is never
taken) is run three times: as XenonRecomp would write it (clang), optimized (clang), and optimized with ctx in a processor register like on
the 3DS (g++, WII_CTX_REG). After every call: results, kept registers, r1 and all data in RAM must be equal.
Skips without ppc/ (its headers are used) and ~/XenonRecomp's (build_launcher.sh). usage: test_ppc_opt_fuzz.py [SEEDS 6] [FIRST 1]"""
import os, random, re, shutil, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__)); os.chdir(HERE)
if not os.path.exists('ppc/ppc_context.h'): print('ppc_opt fuzz: SKIPPED (no ppc/)'); sys.exit(0)
SEEDS, FIRST = (int(sys.argv[i]) if len(sys.argv) > i else d for i, d in ((1, 6), (2, 1)))
T = 'build/ppc_opt_fuzz'; N = 150; BASE, DATA, STACK = 0x80A00000, 0x80400000, 0x80500000
def s32(v): return v - (1 << 32) if v & 0x80000000 else v
name = lambda i: f'sub_{BASE + 0x400 * i:08X}'

class Gen:
    """one function: d = registers with a value (r numbers, 100 + f numbers); kept = the callee-saved ones it uses"""
    def __init__(g, R, i, sigs):
        g.R, g.i, g.sigs, g.o, g.lab = R, i, sigs, [], 0
        ng, nf = R.choice([0, 1, 1, 2, 2, 3, 3, 4, 5, 6]), R.choice([0, 0, 0, 1, 2])
        g.ptr = ng > 0 and R.random() < .4; g.ret = R.choice([None, 3, 3, 3, 101]); g.sig = (ng, nf, g.ptr, g.ret)
        g.leaf = i < 12 or R.random() < .25; g.frame = not g.leaf or R.random() < .3
        g.gs = R.sample(range(26, 32), R.randint(0, 4)) if g.frame else []; g.fs = R.sample(range(29, 32), R.randint(0, 2)) if g.frame else []
        g.size = 160; g.d = set(range(3, 3 + ng)) | {101 + k for k in range(nf)}; g.arr = False; g.lock = set(); g.p = {3} if g.ptr else set()     # p: hold an address
        g.ghost = None
    def L(g, s): g.o.append(s)
    def ri(g): c = [x for x in g.d if x < 100 and x not in g.p]; return g.R.choice(c) if c else None
    def rf(g): c = [x for x in g.d if x >= 100]; return g.R.choice(c) - 100 if c else None
    def wi(g): return g.R.choice([x for x in [0, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12] + g.gs * 3 if x not in g.lock])
    def wf(g): return g.R.choice([0, 1, 2, 3, 4, 8] + g.fs * 2)
    def set(g, r): g.d.add(r); g.p.discard(r)
    def mem(g):
        """register + offset of a word that may be read and written"""
        c = [x for x in g.p if x in g.d]
        if c and g.R.random() < .6: return g.R.choice(c), 4 * g.R.randint(0, 3)
        if g.arr and g.R.random() < .5: return 1, 8 + 4 * g.R.randint(0, 3)
        b = g.wi()
        while b == 0: b = g.wi()
        g.L(f'ctx.r{b}.s64 = {s32(DATA)};'); g.set(b); g.d.discard(b); return b, 4 * g.R.randint(0, 63)
    def stmt(g):
        R, a, b, f = g.R, g.ri(), g.ri(), g.rf(); k = R.random()
        if a is None: w = g.wi(); g.L(f'ctx.r{w}.s64 = {R.randint(-99, 99999)};'); g.set(w); return
        if k < .30:
            w = g.wi()
            g.L(R.choice([f'ctx.r{w}.u64 = ctx.r{a}.u64 + ctx.r{b}.u64;', f'ctx.r{w}.s64 = ctx.r{a}.s64 + {R.randint(-500, 500)};', f'ctx.r{w}.u64 = ctx.r{a}.u32 & 0x{R.randint(1, 255):X};',
                          f'ctx.r{w}.u64 = ctx.r{a}.u32 ^ ctx.r{b}.u32;', f'ctx.r{w}.s64 = int64_t(ctx.r{a}.s32) * int64_t(ctx.r{b}.s32);', f'ctx.r{w}.u64 = __builtin_rotateleft32(ctx.r{a}.u32, {R.randint(1, 31)}) & 0xFFFFFFFE;',
                          f'ctx.r{w}.u64 = ctx.r{a}.u64;', f'ctx.r{w}.s64 = ctx.r{a}.s16;'])); g.set(w)
        elif k < .45: m, o = g.mem(); w = g.wi(); g.L(f'ctx.r{w}.u64 = PPC_LOAD_U{R.choice([32, 32, 16, 8])}_INL(ctx.r{m}.u32 + {o});'); g.set(w)
        elif k < .60:
            m, o = g.mem(); a = g.ri()
            if a is not None: n = R.choice([32, 32, 16, 8]); g.L(f'PPC_STORE_U{n}_INL(ctx.r{m}.u32 + {o}, ctx.r{a}.u{n});')
        elif k < .70: m, o = g.mem(); w = g.wf(); g.L(f'{{ uint32_t ea = ctx.r{m}.u32 + ({o}); wii_ps_fill(&ctx.f{w}, wii_bits_f64(wii_single_to_double_bits(wii_load_u32(ea)))); }}'); g.d.add(100 + w)
        elif f is None: return
        elif k < .80: m, o = g.mem(); g.L(f'temp.f32 = float(ctx.f{f}.f64);'); g.L(f'PPC_STORE_U32_INL(ctx.r{m}.u32 + {o}, temp.u32);')
        elif k < .92: w = g.wf(); g.L(f'wii_ps_fill(&ctx.f{w}, wii_force_single(ctx.f{f}.ps0 {R.choice("+-*")} ctx.f{g.rf()}.ps0));'); g.d.add(100 + w)
        else: w = g.wf(); g.L(f'ctx.f{w}.f64 = ctx.f{f}.f64;'); g.d.add(100 + w)
    def call(g):
        R = g.R; j = R.randrange(-1, g.i); ng, nf, ptr, ret = g.sigs[j] if j >= 0 else (2, 1, False, 3)      # -1: the hook
        via = R.random() < .25
        for r in range(3, 3 + ng):
            if r == 3 and ptr:
                if g.arr and R.random() < .6: g.L('ctx.r3.s64 = ctx.r1.s64 + 8;')
                else: g.L(f'ctx.r3.s64 = {s32(DATA)};'); g.L(f'ctx.r3.s64 = ctx.r3.s64 + {16 * R.randint(0, 15)};')
                g.set(3); g.p.add(3)
            elif r not in g.d or r in g.p or R.random() < .5:
                c = [x for x in g.d if x < 100 and x not in g.p and not 3 <= x < r]
                g.L(f'ctx.r{r}.u64 = ctx.r{R.choice(c)}.u64;' if c and R.random() < .7 else f'ctx.r{r}.s64 = {R.randint(-9, 9)};'); g.set(r)
        for f in range(1, 1 + nf):
            if 100 + f not in g.d: c = g.rf(); g.L(f'ctx.f{f}.f64 = ctx.f{c}.f64;' if c is not None else f'wii_ps_fill(&ctx.f{f}, wii_bits_f64(wii_single_to_double_bits(0x3FC00000u)));'); g.d.add(100 + f)
        g.L(f'ctx.lr = 0x{BASE + 0x400 * g.i + 4 * (len(g.o) % 200):08X};')
        if via: g.L(f'ctx.r12.s64 = {s32(BASE + 0x400 * max(j, 0) if j >= 0 else 0x80AF0000)};'); g.L('ctx.ctr.u64 = ctx.r12.u64;'); g.L('PPC_CALL_INDIRECT_FUNC(ctx.ctr.u32);')
        else: g.L(f'{name(j) if j >= 0 else "sub_80AF0000"}(ctx, base);')
        g.d = {x for x in g.d if 14 <= x < 100 or x >= 114}; g.p &= g.d
        if ret: g.d.add(ret)
    def cond(g):
        a = g.ri()
        if a is None: g.L('ctx.r0.s64 = 5;'); g.set(0); a = 0
        g.L(f'ctx.cr0.compare<{g.R.choice(["int32_t", "int32_t"])}>(ctx.r{a}.s32, {g.R.choice([0, 0, 1, -7, 300])}, ctx.xer);')
        return g.R.choice(['ctx.cr0.eq', '!ctx.cr0.eq', 'ctx.cr0.lt', '!ctx.cr0.gt'])
    def label(g): g.lab += 1; return f'loc_{BASE + 0x400 * g.i + 4 * g.lab:08X}'
    def ending(g):
        if g.ret == 3 and (3 not in g.d or 3 in g.p): a = g.ri(); g.L(f'ctx.r3.u64 = ctx.r{a}.u64;' if a is not None else 'ctx.r3.s64 = 1;')
        if g.ret == 101 and 101 not in g.d: f = g.rf(); g.L(f'ctx.f1.f64 = ctx.f{f}.f64;' if f is not None else 'wii_ps_fill(&ctx.f1, wii_bits_f64(wii_single_to_double_bits(0x40200000u)));')
        for f in g.fs: g.L(f'{{ uint32_t ea = ctx.r1.u32 + ({88 + 16 * (f - 29) + 8}); wii_psq_load(&ctx.f{f}, ea, 0, ctx.gqr[0]); }}'); g.L(f'ctx.f{f}.u64 = PPC_LOAD_U64(ctx.r1.u32 + {88 + 16 * (f - 29)});')
        for r in g.gs: g.L(f'ctx.r{r}.u64 = PPC_LOAD_U32_INL(ctx.r1.u32 + {40 + 4 * (r - 26)});')
        if g.frame: g.L(f'ctx.r0.u64 = PPC_LOAD_U32_INL(ctx.r1.u32 + {g.size + 4});'); g.L('ctx.lr = ctx.r0.u64;'); g.L(f'ctx.r1.s64 = ctx.r1.s64 + {g.size};')
        g.L('return;')
    def body(g, depth, n):
        R = g.R
        for _ in range(n):
            k = R.random()
            if k < .22 and not g.leaf: g.call()
            elif k < .34 and depth < 3:                                     # if
                c = g.cond(); l = g.label(); s = (set(g.d), set(g.p)); g.L(f'if ({c}) goto {l};'); g.body(depth + 1, R.randint(1, 4)); g.L(l + ':')
                g.d &= s[0]; g.p = {x for x in g.p if x in s[1] and x in g.d}; g.d -= s[1] - g.p
            elif k < .40 and depth < 2 and [r for r in g.gs if r not in g.lock]:           # counted loop
                r = R.choice([r for r in g.gs if r not in g.lock]); l = g.label(); g.L(f'ctx.r{r}.s64 = {R.randint(1, 3)};'); g.L(l + ':'); g.lock.add(r)
                d = g.d & (set(g.lock)); p = set(g.p); g.d = set(d); g.p = set(); g.body(depth + 1, R.randint(1, 4)); g.lock.discard(r)
                g.L(f'ctx.r{r}.s64 = ctx.r{r}.s64 + -1;'); g.L(f'ctx.cr0.compare<int32_t>(ctx.r{r}.s32, 0, ctx.xer);'); g.L(f'if (!ctx.cr0.eq) goto {l};'); g.set(r)
            elif k < .43 and depth: g.keep = (set(g.d), set(g.p)); c = g.cond(); l = g.label(); g.L(f'if ({c}) goto {l};'); d = (set(g.d), set(g.p)); g.ending(); g.L(l + ':'); g.d, g.p = d
            elif k < .46 and g.ghost and g.ghost not in g.d:                 # a variable without a value on a way never taken
                l = g.label(); w = g.wi(); g.L(f'ctx.r{w}.s64 = 7;'); g.set(w); g.L(f'ctx.cr0.compare<int32_t>(ctx.r{w}.s32, 7, ctx.xer);'); g.L(f'if (ctx.cr0.eq) goto {l};')
                m, o = 13, -20000; g.L(f'PPC_STORE_U32_INL(ctx.r{m}.u32 + {o}, ctx.r{g.ghost}.u32);'); g.L(l + ':')
            else: g.stmt()
    def text(g):
        g.o = []
        if g.frame:
            g.L(f'ea = -{g.size} + ctx.r1.u32;'); g.L('PPC_STORE_U32_INL(ea, ctx.r1.u32);'); g.L('ctx.r1.u32 = ea;'); g.L('ctx.r0.u64 = ctx.lr;'); g.L(f'PPC_STORE_U32_INL(ctx.r1.u32 + {g.size + 4}, ctx.r0.u32);')
            for r in g.gs: g.L(f'PPC_STORE_U32_INL(ctx.r1.u32 + {40 + 4 * (r - 26)}, ctx.r{r}.u32);')
            for f in g.fs: g.L(f'PPC_STORE_U64(ctx.r1.u32 + {88 + 16 * (f - 29)}, ctx.f{f}.u64);'); g.L(f'{{ uint32_t ea = ctx.r1.u32 + ({88 + 16 * (f - 29) + 8}); wii_psq_store(&ctx.f{f}, ea, 0, ctx.gqr[0]); }}')
            if g.R.random() < .6:
                g.L('ctx.r0.s64 = 77;'); g.arr = True
                for k in range(4): g.L(f'PPC_STORE_U32_INL(ctx.r1.u32 + {8 + 4 * k}, ctx.r0.u32);')
            if g.gs and g.R.random() < .5: g.ghost = g.gs[-1]; g.lock.add(g.ghost)
        g.body(0, g.R.randint(1, 5 if g.leaf else 14)); g.ending()
        t = f'__attribute__((alias("__imp__{name(g.i)}"))) PPC_WEAK_FUNC({name(g.i)});\nPPC_FUNC_IMPL(__imp__{name(g.i)}) {{\n\tPPC_FUNC_PROLOGUE();\n\tPPCRegister temp{{}};\n\tuint32_t ea{{}};\n'
        return t + ''.join((s if s.endswith(':') else '\t' + s) + '\n' for s in g.o) + '}\n\n'

HOOK = '''#include "ppc_recomp_shared.h"
#include "wii_mem.h"
#include "wii_funcs.h"
#include "wii_hooks.h"
#include "wii_ctxreg.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <sys/mman.h>
WII_HOOK(80AF0000, "made up", 4, 0u, "reads r3 r4 f1, calls back into the game, returns r3")
{
    const uint32_t a = ctx.r3.u32, b = ctx.r4.u32; const double f = ctx.f1.ps0;
    ctx.r4.u32 = 0xDEAD0004u; ctx.r5.u32 = 0xDEAD0005u; ctx.r12.u32 = 0xDEAD000Cu; ctx.f2.ps0 = 1e30;
    if (a %% 5 == 1) { PPCRegister r1 = ctx.r1; ctx.r1.u32 -= 64; ctx.r3.u32 = b; wii_call_guest((PPCFunc*)wii_func_lookup(%s), ctx, base); ctx.r1 = r1; }
    ctx.r3.u32 = a * 31 + b + (uint32_t)(int64_t)(f > -1e6 && f < 1e6 ? f * 16 : 3);
}
/* a signalling NaN copied by lfs + stfs: the optimized code keeps its bits like the Wii, the plain code makes it a quiet one */
static uint32_t H(uint32_t h, uint32_t v) { if ((v & 0x7F800000u) == 0x7F800000u && v & 0x7FFFFFu) v |= 0x400000u; return (h ^ v) * 0x01000193u; }
int main(int argc, char** argv)
{
    uint8_t* const m = (uint8_t*)mmap(WII_FLAT_PTR(0x80000000u), 0x6000000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (m != WII_FLAT_PTR(0x80000000u)) return 1;
    wii_mem_init(m, WII_FLAT_PTR(0x80000000u + WII_MEM2_PHYS));
    static uint32_t g[%d]; static void* p[%d]; size_t n = 0;
    for (size_t i = 0; PPCFuncMappings[i].guest; i++, n++) { g[n] = (uint32_t)PPCFuncMappings[i].guest; p[n] = (void*)PPCFuncMappings[i].host; }
    if (!wii_funcs_init(g, p, n)) return 1;
    static PPCContext c;
    for (size_t i = 0; i + 1 < n; i++) for (uint32_t t = 0; t < 4; t++) {
        std::memset(&c, 0, sizeof c);
        for (uint32_t k = 0; k < 256; k += 4) wii_store_u32(%du + k, (uint32_t)(i * 77 + k * 2654435761u + t));
        PPCRegister* r = &c.r0; (void)r;
        c.r1.u32 = %du; c.r2.u32 = 0x80433080u; c.r13.u32 = 0x8042F680u;
        c.r3.u32 = ptr[i] ? %du + 16 * t : t * 3; c.r4.u32 = 5 - t; c.r5.u32 = 0x1234u * t; c.r6.u32 = t ? 0u - t : 9; c.r7.u32 = 100 + t; c.r8.u32 = 1u << t;
        c.r26.u32 = 26; c.r27.u32 = 27; c.r28.u32 = 28; c.r29.u32 = 29; c.r30.u32 = 30; c.r31.u32 = 31;
        c.f1.ps0 = c.f1.ps1 = 1.5 * t; c.f2.ps0 = c.f2.ps1 = -0.25; c.f29.ps0 = 29; c.f30.ps0 = 30; c.f31.ps0 = 31;
        wii_call_guest((PPCFunc*)p[i], c, wii_mem1);
        uint32_t h = 0x811C9DC5u;
        if (argc > 2 && i == std::strtoul(argv[1], nullptr, 0) && t == std::strtoul(argv[2], nullptr, 0)) for (uint32_t k = 0; k < 256; k += 4) std::printf("  word %%u %%08X\\n", k, wii_load_u32(%du + k));     /* run FUNCTION CASE: its data */
        for (uint32_t k = 0; k < 256; k += 4) h = H(h, wii_load_u32(%du + k));
        for (uint32_t v : {c.r1.u32, c.r2.u32, c.r13.u32}) h = H(h, v);
        for (uint32_t v : {c.r26.u32, c.r27.u32, c.r28.u32, c.r29.u32, c.r30.u32, c.r31.u32, (uint32_t)c.f29.ps0, (uint32_t)c.f30.ps0, (uint32_t)c.f31.ps0}) h = H(h, v);
        uint64_t f; std::memcpy(&f, &c.f1.ps0, 8); if (c.f1.ps0 != c.f1.ps0) f = 0x7FF8000000000000ull;
        std::printf("%%u/%%u %%08X r3 %%08X f1 %%016llX\\n", (unsigned)i, t, h, ret[i] == 3 ? c.r3.u32 : 0, ret[i] == 101 ? (unsigned long long)f : 0ull);
    }
    std::printf("hook calls %%u\\n", (unsigned)wii_hook_first()->calls);
}
'''
X = os.path.expanduser('~/XenonRecomp')
def sh(cmd):
    r = subprocess.run(cmd, shell=True, capture_output=True, text=True, executable='/bin/bash')
    if r.returncode: print(cmd[:300]); print((r.stdout + r.stderr)[-3000:]); sys.exit('FAILED')
    return r.stdout
fails = total = 0; stats = []
for seed in range(FIRST, FIRST + SEEDS):
    R = random.Random(seed); shutil.rmtree(T, ignore_errors=True); os.makedirs(f'{T}/ppc'); sigs, fn = [], []
    for i in range(N): g = Gen(R, i, sigs); fn.append(g.text()); sigs.append(g.sig)
    names = [name(i) for i in range(N)]
    for h in ('ppc_context.h', 'ppc_config.h'): shutil.copy(f'ppc/{h}', f'{T}/ppc/{h}')
    open(f'{T}/ppc/ppc_recomp_shared.h', 'w').write('#pragma once\n#include "ppc_config.h"\n#include "ppc_context.h"\n' + ''.join(f'PPC_EXTERN_FUNC({n});\n' for n in names + ['sub_80AF0000']))
    hk = '__attribute__((alias("__imp__sub_80AF0000"))) PPC_WEAK_FUNC(sub_80AF0000);\nPPC_FUNC_IMPL(__imp__sub_80AF0000) {\n\tPPC_FUNC_PROLOGUE();\n\tctx.r3.s64 = 0;\n\treturn;\n}\n\n'
    for k in range(3): open(f'{T}/ppc/ppc_recomp.{k}.cpp', 'w').write('#include "ppc_recomp_shared.h"\n\n' + ''.join(fn[k::3]) + (hk if k == 0 else ''))
    open(f'{T}/ppc/ppc_func_mapping.cpp', 'w').write('#include "ppc_recomp_shared.h"\n\nPPCFuncMapping PPCFuncMappings[] = {\n' + ''.join(f'\t{{ 0x{n[4:]}, {n} }},\n' for n in names + ['sub_80AF0000']) + '\t{ 0, nullptr }\n};\n')
    back = next(i for i, s in enumerate(sigs) if s[0] == 1 and not s[1] and not s[2] and not re.search(r'sub_\w+\(ctx, base\)|INDIRECT', fn[i]))      # calls nobody: no way back to the hook
    main = HOOK % (f'0x{name(back)[4:]}u', N + 2, N + 2, DATA, STACK, DATA, DATA, DATA)
    open(f'{T}/main.cpp', 'w').write(main.replace('int main(int', f'static const int ptr[] = {{{", ".join(str(int(s[2])) for s in sigs)}}}, ret[] = {{{", ".join(str(s[3] or 0) for s in sigs)}}};\nint main(int'))
    log = sh(f'python3 tools/ppc_opt.py --in {T}/ppc --out {T}/opt --mock {T}/main.cpp --no-hints')
    if seed == FIRST: stats = [l for l in log.split('\n') if 'param' in l or 'inlined' in l or 'frames' in l]
    out = {}
    for tag, src, cxx, cc, fl in (('plain', 'ppc', 'clang++', 'clang', ''), ('opt', 'opt', 'clang++', 'clang', ''), ('reg', 'opt', 'g++', 'gcc', '-DWII_CTX_REG')):
        F = f'-w -O1 -fno-strict-aliasing -DWII_PS_FAST_MADD -DWII_FLAT_RAM {fl} -I{T}/{src} -I. -I{X}/XenonUtils -I{X}/thirdparty/simde'
        sh(f'mkdir -p {T}/{tag}; for f in wii_mem wii_funcs wii_ctxreg wii_hooks wii_hle; do {cc} -std=gnu11 {F} -c $f.c -o {T}/{tag}/$f.o & done; for f in {T}/{src}/*.cpp {T}/main.cpp; do {cxx} -std=c++20 {F} -c $f -o {T}/{tag}/$(basename $f).o & done; '
           f'wait; {cxx} {T}/{tag}/*.o -o {T}/{tag}/run -lm')
        out[tag] = sh(f'timeout 60 {T}/{tag}/run').split('\n')
    a = out['plain']; total += len(a) - 1
    for tag in ('opt', 'reg'):
        bad = [(x, y) for x, y in zip(a, out[tag]) if x != y]
        if bad or len(a) != len(out[tag]): fails += 1; print(f'seed {seed}: {tag} differs in {len(bad)} of {len(a)} lines, first: {bad[:2]}')
    if fails: break
if not fails: shutil.rmtree(T, ignore_errors=True)
print('; '.join(stats))
print(f'ppc_opt fuzz: {SEEDS} programs of {N} functions, {total} results compared twice: ' + ('all equal' if not fails else 'FAILED (kept in ' + T + ')'))
sys.exit(fails > 0)
