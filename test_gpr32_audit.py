#!/usr/bin/env python3
"""32-bit GPR audit of the generated code (upstream_fixes/fix_gpr32.py, WII-PATCH 4f).
With 32-bit unsigned storage, a GPR's .s64/.u64 may only be written, copied or used in wrapping
add/sub/mul/neg and bitwise ops. Anything that needs the sign or the upper 32 bits would silently change
meaning, so every such use in ppc/*.cpp fails this test: .s64 or .u64 of r0-r31/ctr/reserved/temp
compared, shifted right, divided, converted (int64_t(), double(), float()), shifted left by >= 32,
rotateleft64, and the sld/srd shift guard (.u8 & 0x40) of PPC64-only instructions.
Skipped if ppc/ does not exist or with --matcher-only (run_all_tests.sh: ppc/ may predate the patch;
rerun_all.sh runs the full audit right after regenerating ppc/). The matcher is checked first on lines that must and must not match."""
import glob, os, re, sys
HERE = os.path.dirname(os.path.abspath(__file__))
G = r'(?:ctx\.)?(?:r\d{1,2}|ctr|reserved|temp)\.(?:s64|u64)'
BAD = [
    ('compare', re.compile(G + r'\s*(?:<|>|<=|>=)(?![<>])')),
    ('compare (rhs)', re.compile(r'(?<![<>])(?:<|>|<=|>=)\s*' + G)),
    ('shift right', re.compile(G + r'\s*>>')),
    ('divide/modulo', re.compile(G + r'\s*[/%]')),
    ('divide (rhs)', re.compile(r'[/%]\s*' + G)),
    ('64-bit conversion', re.compile(r'(?:int64_t|uint64_t|double|float)\s*\(\s*' + G)),
    ('shift left >= 32', re.compile(G + r'\s*<<\s*(?:3[2-9]|[4-6]\d)\b')),
    ('rotateleft64', re.compile(r'__builtin_rotateleft64')),
    ('PPC64 shift guard', re.compile(r'\.u8 & 0x40\b')),
]
def hits(line):
    code = line.split('//', 1)[0]
    return [n for n, rx in BAD if rx.search(code)]
OK = BAD_N = 0
def check(c, m):
    global OK, BAD_N
    if c: OK += 1
    else: BAD_N += 1; print('FAIL', m)
must = ['\tctx.xer.ca = (ctx.r3.s64 < 0);', '\tctx.r3.s64 = ctx.r4.s64 >> 2;', '\tctx.r3.u64 = __builtin_rotateleft64(ctx.r4.u32 | (ctx.r4.u64 << 32), 2) & 0xFC;',
        '\tctx.r5.u64 = ctx.r6.u64 / ctx.r7.u64;', '\tctx.f1.f64 = double(ctx.r3.s64);', '\tif (temp.u64 > 0x3F) temp.u64 = 0x3F;',
        '\tctx.r3.u64 = ctx.r4.u8 & 0x40 ? 0 : (ctx.r5.u64 << (ctx.r4.u8 & 0x7F));', '\tctx.r3.s64 = int64_t(ctx.r4.s64) * 3;']
mustnot = ['\tctx.r3.s64 = ctx.r3.s64 + 32104;', '\tctx.r0.u64 = __builtin_rotateleft32(ctx.r3.u32, 2) & 0xFFFFFFFC;', '\tctx.r4.s64 = -ctx.r5.s64;',
           '\tctx.r3.s64 = (int64_t(ctx.r4.s32) * int64_t(ctx.r5.s32)) >> 32;', '\tctx.r3.u64 = ctx.r3.u64 << 2;', '\tctx.f1.u64 = ctx.f2.u64 >> 3;',
           '\tctx.cr0.compare<int32_t>(ctx.r3.s32, 0, ctx.xer);', '\t// srad r3,r4,r5  ctx.r3.s64 >> 2', '\tctx.lr = ctx.r0.u64;',
           '\tctx.r3.u64 = ctx.r4.u64 ^ ctx.r5.u64;', '\tctx.r3.u64 = ~ctx.r4.u64 + ctx.r5.u64 + ctx.xer.ca;']
for l in must: check(hits(l), f'matcher must flag: {l.strip()}')
for l in mustnot: check(not hits(l), f'matcher must not flag: {l.strip()} -> {hits(l)}')
files = [] if '--matcher-only' in sys.argv else sorted(glob.glob(os.path.join(HERE, 'ppc', 'ppc_recomp.*.cpp')))
if not files:
    print(f'gpr32 audit: matcher {OK} passed, {BAD_N} failed; generated code SKIPPED (no ppc/)'); sys.exit(1 if BAD_N else 0)
found = {}
for f in files:
    for k, line in enumerate(open(f)):
        for n in hits(line):
            found.setdefault(n, []).append(f'{os.path.basename(f)}:{k + 1}: {line.strip()[:120]}')
for n, l in sorted(found.items()):
    check(False, f'{n}: {len(l)} line(s), e.g. ' + ' | '.join(l[:3]))
check(True, 'generated code scanned')
print(f'gpr32 audit: {OK} passed, {BAD_N} failed ({len(files)} generated files)')
sys.exit(1 if BAD_N else 0)
