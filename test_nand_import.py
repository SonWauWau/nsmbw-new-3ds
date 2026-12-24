#!/usr/bin/env python3
"""Synthetic NAND only. Checks: only two files copied, serial zeroed, rest untouched, read-only, source unchanged."""
import os, shutil, stat, subprocess, sys, tempfile
from nand_import import crypt, SYSCONF, SETTING
HERE = os.path.dirname(os.path.abspath(__file__))
T = tempfile.mkdtemp(); src, dst = f'{T}/src', f'{T}/dst'
plain = b'AREA=USA\r\nMODEL=RVL-001(USA)\r\nCODE=LU\r\nSERNO=987654321\r\nVIDEO=NTSC\r\n'.ljust(256, b'\0')
files = {SYSCONF: b'SCv0' + bytes(100), SETTING: crypt(plain), 'shared2/sys/other': b'secret'}
for rel, data in files.items():
    os.makedirs(os.path.dirname(f'{src}/{rel}'), exist_ok=True); open(f'{src}/{rel}', 'wb').write(data)
run = lambda: subprocess.run([sys.executable, f'{HERE}/nand_import.py', src, dst], capture_output=True, text=True)
r = run(); assert r.returncode == 0, r.stderr
assert run().returncode == 0                                   # re-import over read-only files works
got = sorted(os.path.relpath(os.path.join(d, f), dst) for d, _, fs in os.walk(dst) for f in fs)
assert got == sorted([SYSCONF, SETTING]), got
out = crypt(open(f'{dst}/{SETTING}', 'rb').read())
assert out == plain.replace(b'987654321', b'000000000') and '987654321' not in r.stdout
assert all(stat.S_IMODE(os.stat(f'{dst}/{p}').st_mode) == 0o400 for p in got)
assert all(open(f'{src}/{p}', 'rb').read() == d for p, d in files.items())
shutil.rmtree(dst); open(f'{src}/{SETTING}', 'wb').write(bytes(256))
assert run().returncode != 0 and not os.path.exists(dst)       # unreadable setting.txt: nothing copied
shutil.rmtree(T); print('nand import tests: passed')
