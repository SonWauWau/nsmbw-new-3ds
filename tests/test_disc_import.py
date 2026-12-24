#!/usr/bin/env python3
"""Tests disc_import.py on a synthetic extract (written here): copy, read-only, refusals copy nothing.
If ./private_disc exists (wauwau's own disc, never distributed), also re-checks it against its FST.
Proves only the copy/validation logic and that the folder matches its own FST, nothing about the game."""
import os, shutil, struct, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import disc_import  # noqa: E402

OK = BAD = 0
def check(c, m):
    global OK, BAD
    if c: OK += 1
    else: BAD += 1; print('FAIL', m)

def fst_bytes(c_size):
    names = ['', 'a.bin', 'dir', 'sub', 'c.bin', 'b.bin', 'z.bin']
    ent = [(1, 0, 7), (0, 0x10000 // 4, 100), (1, 0, 6), (1, 2, 5), (0, 0x30000 // 4, c_size), (0, 0x20000 // 4, 64), (0, 0x40000 // 4, 40)]
    out, strs = b'', b''
    for (t, w1, w2), n in zip(ent, names):
        out += struct.pack('>III', t << 24 | len(strs), w1, w2); strs += n.encode() + b'\0'
    b = out + strs
    return b + b'\0' * (-len(b) % 4)

def make(root, game=b'SMNE01', c_size=48, fst_delta=0):
    for d in ('sys', 'files/dir/sub'):
        os.makedirs(os.path.join(root, d), exist_ok=True)
    fst = fst_bytes(c_size)
    boot = bytearray(0x440); boot[:6] = game; boot[7] = 1
    boot[0x18:0x1C] = b'\x5D\x1C\x9E\xA3'
    struct.pack_into('>III', boot, 0x420, 0x2000, 0x2400, (len(fst) + fst_delta) // 4)
    data = {'sys/boot.bin': bytes(boot), 'sys/fst.bin': fst, 'sys/bi2.bin': b'\1' * 0x2000, 'sys/apploader.img': b'\2' * 64,
            'sys/main.dol': b'\3' * 256, 'files/a.bin': bytes(range(100)), 'files/dir/b.bin': b'\4' * 64,
            'files/dir/sub/c.bin': b'\5' * 48, 'files/z.bin': b'\6' * 40, 'files/stray.txt': b'not in the FST'}
    for k, v in data.items():
        with open(os.path.join(root, k), 'wb') as f: f.write(v)
    return data

def run(src, dest, *extra):
    return subprocess.run([sys.executable, os.path.join(HERE, 'disc_import.py'), src, dest, *extra], capture_output=True, text=True)

tmp = tempfile.mkdtemp(prefix='t_disc_import_', dir=os.path.join(HERE, 'build'))
try:
    src, dest = os.path.join(tmp, 'extract'), os.path.join(tmp, 'private_disc')
    data = make(src)
    check(sorted(p for p, _, _ in disc_import.fst_files(data['sys/fst.bin'])) == ['a.bin', 'dir/b.bin', 'dir/sub/c.bin', 'z.bin'],
          'FST walk: nested dirs closed before b.bin and z.bin')
    r = run(src, dest)
    check(r.returncode == 0 and 'copied 4 FST files + 5 sys files' in r.stdout, f'import ok: {r.stdout}{r.stderr}')
    for k, v in data.items():
        p = os.path.join(dest, k)
        if k == 'files/stray.txt':
            check(not os.path.exists(p), 'files not listed in the FST are not copied')
        else:
            check(os.path.isfile(p) and open(p, 'rb').read() == v, f'{k} copied')
            check(os.path.isfile(p) and not os.stat(p).st_mode & 0o222, f'{k} read-only')
    check(not os.path.exists(dest + '.tmp'), 'no temporary folder left')
    r = run(src, dest)
    check(r.returncode == 0, 'second import replaces the first')
    # refusals copy nothing
    for name, kw, msg in (('wrong game', {'game': b'SMNP01'}, 'game ID SMNP01, expected SMNE01'),
                          ('size', {'c_size': 52}, 'files/dir/sub/c.bin: 48 bytes, the FST says 52'),
                          ('fst size', {'fst_delta': 4}, 'boot.bin says')):
        s2, d2 = os.path.join(tmp, 'x_' + name), os.path.join(tmp, 'd_' + name)
        make(s2, **kw)
        r = run(s2, d2)
        check(r.returncode != 0 and msg in r.stderr and 'nothing copied' in r.stderr and not os.path.exists(d2),
              f'refusal {name}: {r.stderr.strip()}')
    s3, d3 = os.path.join(tmp, 'x_missing'), os.path.join(tmp, 'd_missing')
    make(s3); os.remove(os.path.join(s3, 'files', 'z.bin'))
    r = run(s3, d3)
    check(r.returncode != 0 and 'files/z.bin missing' in r.stderr and not os.path.exists(d3), f'refusal missing: {r.stderr}')
finally:
    shutil.rmtree(tmp, ignore_errors=True)

real = os.path.join(HERE, 'private_disc')
if os.path.isdir(real):
    try:
        boot, files = disc_import.check(real, 'SMNE01')
        check(len(files) > 0, 'private_disc has FST files')
        print(f'private_disc: {boot[:6].decode()} rev {boot[7]}, {len(files)} FST files match their FST sizes')
    except (OSError, ValueError) as e:
        check(False, f'private_disc does not match its FST: {e}')
else:
    print('private_disc: absent, real-disc check SKIPPED')
print(f'disc import: {OK} passed, {BAD} failed')
sys.exit(1 if BAD else 0)
