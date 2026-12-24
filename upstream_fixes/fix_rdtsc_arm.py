#!/usr/bin/env python3
"""WII-PATCH 4h: __rdtsc() for the 3DS (32-bit ARM11), so ppc_context.h compiles with devkitARM unmodified.
usage: python3 fix_rdtsc_arm.py ~/XenonRecomp      (idempotent; needs apply_wii_patch.py first)

Upstream ppc_context.h has __rdtsc for x86-64 (intrinsic) and AArch64 (cntvct_el0) and `#error` for anything
else, so the 3DS build hit "Missing implementation for __rdtsc()" (measure_arm_size.py worked around it with a
stub in a copy). No generated ppc/*.cpp calls __rdtsc (0 files on 2026-12-12); the guest time base comes from
wii_hle.c. This only makes the header compile and gives a real monotonic counter if anything ever uses it.

3DS branch: libctru's svcGetSystemTick() (u64, 268,111,856 Hz ARM11 ticks). Checked 2026-12-12 against devkitPro's
libctru.a (svc.o: `svc 0x28; bx lr`) and libctru/include/3ds/svc.h (`u64 svcGetSystemTick(void);`, 3ds.h wraps its
headers in extern "C", so this declaration matches when both are included). Only taken with __3DS__ (devkitARM
3ds_rules define it); other 32-bit ARM targets still hit upstream's #error."""
import os, sys
p = os.path.join(sys.argv[1] if len(sys.argv) > 1 else '.', 'XenonUtils', 'ppc_context.h')
s = open(p).read()
if 'WII-PATCH 4h' in s: print('already patched'); sys.exit(0)
if 'WII-PATCH' not in s: print('run apply_wii_patch.py first'); sys.exit(1)

A = '''#elif !defined(__x86_64__) && !defined(_M_X64)
#   error "Missing implementation for __rdtsc()"
#endif
'''
N = '''#elif defined(__arm__) && defined(__3DS__) // WII-PATCH 4h: 3DS ARM11 system tick (libctru, svc 0x28)
extern "C" uint64_t svcGetSystemTick(void);
inline uint64_t __rdtsc()
{
    return svcGetSystemTick();
}
''' + A
if s.count(A) != 1:
    print(f'ANCHOR NOT FOUND (count {s.count(A)}): rdtsc fallback'); sys.exit(1)
s = s.replace(A, N)
open(p, 'w').write(s)
print('patched: WII-PATCH 4h (__rdtsc on 3DS = svcGetSystemTick)')
