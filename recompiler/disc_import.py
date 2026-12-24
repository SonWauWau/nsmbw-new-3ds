#!/usr/bin/env python3
"""Copy the extracted data partition of your own NSMBW disc (Dolphin: right-click the game > Properties >
Filesystem > Data partition > Extract Entire Partition) into ./private_disc/, read-only.
Copies sys/{boot.bin,bi2.bin,apploader.img,main.dol,fst.bin} and exactly the files the FST lists.
Checks first, copies nothing on any mismatch: Wii disc magic, game ID, fst.bin size against boot.bin,
every FST file present with the size the FST gives.
usage: python3 disc_import.py <extracted partition dir> [dest] [--game SMNE01]
private_disc/ is game data: gitignored, never put it in an archive, a log you share or the docs."""
import os, shutil, struct, sys

SYS = ('boot.bin', 'bi2.bin', 'apploader.img', 'main.dol', 'fst.bin')


def fst_files(fst):
    """Yields (path below files/, disc offset in bytes, size) for every file entry of a Wii FST."""
    if len(fst) < 12 or fst[0] != 1:
        raise ValueError('fst.bin: entry 0 is not the root directory')
    n = struct.unpack_from('>I', fst, 8)[0]
    if n * 12 > len(fst):
        raise ValueError(f'fst.bin: {n} entries do not fit in {len(fst)} bytes')
    strings, stack = n * 12, [(n, '')]
    for i in range(1, n):
        w0, w1, w2 = struct.unpack_from('>III', fst, 12 * i)
        while len(stack) > 1 and i >= stack[-1][0]:
            stack.pop()
        end = fst.find(b'\0', strings + (w0 & 0xFFFFFF))
        if end < 0:
            raise ValueError(f'fst.bin: entry {i} name out of range')
        path = stack[-1][1] + fst[strings + (w0 & 0xFFFFFF):end].decode('ascii')
        if w0 >> 24 == 1:
            if not (i < w2 <= stack[-1][0]):
                raise ValueError(f'fst.bin: directory {path} has a bad end index {w2}')
            stack.append((w2, path + '/'))
        elif w0 >> 24 == 0:
            yield path, w1 * 4, w2
        else:
            raise ValueError(f'fst.bin: entry {i} has type {w0 >> 24}')


def check(src, game):
    """Returns (boot, list of files) or raises ValueError. Only reads src."""
    with open(os.path.join(src, 'sys', 'boot.bin'), 'rb') as f:
        boot = f.read()
    if len(boot) != 0x440 or boot[0x18:0x1C] != b'\x5D\x1C\x9E\xA3':
        raise ValueError('sys/boot.bin is not a Wii disc header (size or magic)')
    if game and boot[:6] != game.encode():
        raise ValueError(f'sys/boot.bin: game ID {boot[:6].decode("ascii", "replace")}, expected {game}')
    with open(os.path.join(src, 'sys', 'fst.bin'), 'rb') as f:
        fst = f.read()
    if struct.unpack_from('>I', boot, 0x428)[0] * 4 != len(fst):
        raise ValueError(f'sys/fst.bin: {len(fst)} bytes, boot.bin says {struct.unpack_from(">I", boot, 0x428)[0] * 4}')
    for s in SYS:
        if not os.path.isfile(os.path.join(src, 'sys', s)):
            raise ValueError(f'sys/{s} missing')
    files = list(fst_files(fst))
    for path, _, size in files:
        p = os.path.join(src, 'files', path)
        if not os.path.isfile(p):
            raise ValueError(f'files/{path} missing (listed in the FST)')
        if os.path.getsize(p) != size:
            raise ValueError(f'files/{path}: {os.path.getsize(p)} bytes, the FST says {size}')
    return boot, files


def main(src, dest, game):
    try:
        boot, files = check(src, game)
    except (OSError, ValueError) as e:
        sys.exit(f'{e}\nnothing copied')
    tmp = dest + '.tmp'
    for d in (tmp,):
        if os.path.exists(d):
            shutil.rmtree(d)
    os.makedirs(os.path.join(tmp, 'sys'), mode=0o700)
    rels = [('sys/' + s) for s in SYS] + [('files/' + p) for p, _, _ in files]
    total = 0
    for rel in rels:
        out = os.path.join(tmp, rel)
        os.makedirs(os.path.dirname(out), mode=0o700, exist_ok=True)
        shutil.copyfile(os.path.join(src, rel), out)
        os.chmod(out, 0o400)
        total += os.path.getsize(out)
    if os.path.exists(dest):
        shutil.rmtree(dest)
    os.rename(tmp, dest)
    here_dol = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'main.dol')
    same = ''
    if os.path.exists(here_dol):
        with open(here_dol, 'rb') as a, open(os.path.join(dest, 'sys', 'main.dol'), 'rb') as b:
            same = ', sys/main.dol identical to ./main.dol' if a.read() == b.read() else ', WARNING: sys/main.dol differs from ./main.dol'
    print(f'{boot[:6].decode()} disc {boot[6]} revision {boot[7]}: copied {len(files)} FST files + {len(SYS)} sys files, '
          f'{total} bytes, read-only, into {dest}{same}')


if __name__ == '__main__':
    args = [a for a in sys.argv[1:]]
    game = 'SMNE01'
    if '--game' in args:
        k = args.index('--game'); game = args[k + 1]; del args[k:k + 2]
    if not args:
        sys.exit(__doc__)
    main(args[0].rstrip('/'), (args[1] if len(args) > 1 else
         os.path.join(os.path.dirname(os.path.abspath(__file__)), 'private_disc')).rstrip('/'), game)
