#!/usr/bin/env python3
"""ARM11 code size of the recompiled C++ (HANDOFF item 13: code size is the 3DS RAM problem).
usage: python3 measure_arm_size.py [--ppc ppc] [--all | --files 5,30,57] [--wii DIR] [--opt -O2] [-D NAME[=V]]...

Compiles ppc/ppc_recomp.*.cpp for the New 3DS CPU (clang --target=arm-linux-gnueabihf -mcpu=mpcore,
-DWII_PS_FAST_MADD, no call tracing) and prints the summed .text size, per file and in total.
--all extrapolates nothing; with --files the total is also extrapolated by C++ bytes (rough).

--devkitarm (2026-12-12): devkitARM g++ 16.1 with its own newlib/libstdc++ headers = the real 3DS compiler.
Without it: NOT a 3DS build: WSL has no ARM sysroot, so the host's C/C++ headers are borrowed (only declarations
are needed for code size) and __rdtsc is stubbed (no __3DS__ there; with --devkitarm WII-PATCH 4h is used).
--stack-usage FILE (2026-12-12): also compiles with -fstack-usage and writes "function<TAB>bytes<TAB>kind" for every
function (kind: static / dynamic / dynamic,bounded) to FILE, for tools/stack_arm.py.
--wii DIR uses another copy of XenonUtils/wii (for experiments); default ~/XenonRecomp/XenonUtils/wii."""
import argparse, concurrent.futures as cf, glob, os, re, shutil, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
XR = os.environ.get('XENONRECOMP_DIR', os.path.expanduser('~/XenonRecomp'))
ap = argparse.ArgumentParser()
ap.add_argument('--ppc', default=os.path.join(HERE, 'ppc'))
ap.add_argument('--all', action='store_true')
ap.add_argument('--files', default='5,30,57,60,90,110,120,130,150,165,175,185,200,215')
ap.add_argument('--wii', default=os.path.join(XR, 'XenonUtils', 'wii'))
ap.add_argument('--opt', default='-O2')
ap.add_argument('-D', action='append', default=[])
ap.add_argument('--jobs', type=int, default=os.cpu_count())
ap.add_argument('--stack-usage', metavar='FILE', help='write per-function frame sizes (-fstack-usage) to FILE')
ap.add_argument('--devkitarm', action='store_true', help='real 3DS compiler: $DEVKITARM g++ with 3ds_rules flags and its own headers')
a = ap.parse_args()

W = os.path.join(HERE, 'build', 'armsize')
shutil.rmtree(W, ignore_errors=True)
os.makedirs(os.path.join(W, 'stub', 'gnu')); open(os.path.join(W, 'stub', 'gnu', 'stubs-32.h'), 'w').close()
src = os.path.join(W, 'src'); os.makedirs(src)
wii = os.path.join(W, 'inc', 'wii'); shutil.copytree(a.wii, wii)
ctx = open(os.path.join(a.ppc, 'ppc_context.h')).read()
STUB = '#   error "Missing implementation for __rdtsc()"'
if STUB not in ctx: sys.exit('ppc_context.h: __rdtsc anchor not found (stub no longer needed? update this tool)')
if a.devkitarm and 'WII-PATCH 4h' not in ctx: sys.exit('--devkitarm: ppc_context.h lacks WII-PATCH 4h (run ./rerun_all.sh or upstream_fixes/fix_rdtsc_arm.py)')
# devkitARM (-D__3DS__) takes the real 4h branch; the clang estimate (no __3DS__) still needs the stub
open(os.path.join(src, 'ppc_context.h'), 'w').write(ctx if a.devkitarm else ctx.replace(STUB, 'inline uint64_t __rdtsc() { return 0; }  /* measure_arm_size stub */'))
for h in ('ppc_recomp_shared.h', 'ppc_config.h'):
    shutil.copy(os.path.join(a.ppc, h), src)
allf = sorted(glob.glob(os.path.join(a.ppc, 'ppc_recomp.*.cpp')), key=lambda p: int(re.findall(r'\.(\d+)\.cpp$', p)[0]))
pick = allf if a.all else [p for p in allf if int(re.findall(r'\.(\d+)\.cpp$', p)[0]) in {int(x) for x in a.files.split(',')}]
for p in pick: os.symlink(os.path.abspath(p), os.path.join(src, os.path.basename(p)))
cmd = ['clang++', '--target=arm-linux-gnueabihf', '-mcpu=mpcore', '-mfloat-abi=hard', '-mfpu=vfpv2', '-DWII_PS_FAST_MADD',
       '-std=c++20', a.opt, '-w', '-fno-strict-aliasing', *[f'-D{d}' for d in a.D],
       '-isystem', os.path.join(W, 'stub'), '-isystem', '/usr/include/c++/13', '-isystem', '/usr/include/x86_64-linux-gnu/c++/13',
       '-isystem', '/usr/include/x86_64-linux-gnu', '-I', os.path.join(W, 'inc'), '-I', wii,
       '-I', os.path.join(XR, 'XenonUtils'), '-I', os.path.join(XR, 'thirdparty', 'simde')]
SIZE = 'size'
if a.devkitarm:
    dka = os.environ.get('DEVKITARM') or sys.exit('--devkitarm: DEVKITARM not set (. ./devkit_env.sh)')
    cmd = [os.path.join(dka, 'bin', 'arm-none-eabi-g++'), '-march=armv6k', '-mtune=mpcore', '-mfloat-abi=hard', '-mtp=soft',
           '-D__3DS__', '-DWII_PS_FAST_MADD', '-std=c++20', a.opt, '-w', '-fno-strict-aliasing', *[f'-D{d}' for d in a.D],
           '-I', os.path.join(W, 'inc'), '-I', wii, '-I', os.path.join(XR, 'XenonUtils'), '-I', os.path.join(XR, 'thirdparty', 'simde')]
    SIZE = os.path.join(dka, 'bin', 'arm-none-eabi-size')
if a.stack_usage: cmd.append('-fstack-usage')
def one(p):
    s = os.path.join(src, os.path.basename(p)); o = s + '.o'
    r = subprocess.run(cmd + ['-c', s, '-o', o], capture_output=True, text=True)
    if r.returncode: return p, None, r.stderr[:600]
    if a.stack_usage and not os.path.exists(o[:-2] + '.su'): return p, None, 'no .su file written'
    t = int(subprocess.run([SIZE, o], capture_output=True, text=True).stdout.split('\n')[1].split()[0])
    os.remove(o)
    return p, t, ''
tc = to = 0
with cf.ThreadPoolExecutor(a.jobs) as ex:
    for p, t, err in ex.map(one, pick):
        if t is None: sys.exit(f'compile failed: {p}\n{err}')
        c = os.path.getsize(p); tc += c; to += t
        if not a.all: print(f'  {os.path.basename(p):24s} C++ {c / 1e3:8.0f} KB -> text {t / 1e3:8.0f} KB')
tot = sum(os.path.getsize(p) for p in allf)
if a.stack_usage:
    rows = []
    for su in glob.glob(os.path.join(src, '*.su')):
        for line in open(su):
            loc, size, kind = line.rstrip('\n').split('\t')
            m = re.search(r'(__imp__\w+|sub_[0-9A-Fa-f]{8}\w*)', loc)
            rows.append((m.group(1) if m else loc.split(':', 3)[-1], int(size), kind))
    with open(a.stack_usage, 'w') as f:
        for r in rows: f.write('%s\t%d\t%s\n' % r)
    print(f'stack usage: {len(rows)} functions -> {a.stack_usage}')
print(f'{len(pick)} files: C++ {tc / 1e6:.2f} MB -> ARM11 {a.opt} text {to / 1e6:.2f} MB (ratio {to / tc:.3f})')
if not a.all: print(f'extrapolated to all {len(allf)} files ({tot / 1e6:.1f} MB C++): {tot * to / tc / 1e6:.0f} MB  (rough)')
else: print(f'TOTAL ARM text: {to / 1e6:.1f} MB')
