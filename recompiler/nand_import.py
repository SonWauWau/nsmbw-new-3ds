#!/usr/bin/env python3
"""Copy SYSCONF and setting.txt (nothing else) from your own Dolphin NAND into ./private_nand/, read-only,
with the console serial number in setting.txt replaced by zeros. The source is only read.
usage: python3 nand_import.py "<Dolphin Emulator>/Wii" [dest]
private_nand/ is personal data: gitignored, never put it in an archive or in the docs."""
import os, sys
SYSCONF = 'shared2/sys/SYSCONF'
SETTING = 'title/00000001/00000002/data/setting.txt'

def crypt(data):          # setting.txt obfuscation (as Dolphin does it): XOR with a rotating key, symmetric
    key, out = 0x73B5DBFA, bytearray()
    for b in data:
        out.append(b ^ (key & 0xFF))
        key = ((key << 1) | (key >> 31)) & 0xFFFFFFFF
    return bytes(out)

def scrub(enc):
    plain = crypt(enc)
    pos = plain.find(b'SERNO=')
    if not plain.startswith(b'AREA=') or pos < 0:
        sys.exit('setting.txt does not decode as expected, nothing copied')
    i, plain = pos + 6, bytearray(plain)
    while i < len(plain) and plain[i] not in (13, 10, 0):
        plain[i] = ord('0'); i += 1
    return crypt(plain)

def main(src, dest):
    with open(os.path.join(src, SYSCONF), 'rb') as f: sysconf = f.read()
    with open(os.path.join(src, SETTING), 'rb') as f: setting = f.read()
    if sysconf[:4] != b'SCv0': sys.exit('SYSCONF has no SCv0 magic, nothing copied')
    setting = scrub(setting)
    for rel, data in ((SYSCONF, sysconf), (SETTING, setting)):
        p = os.path.join(dest, rel)
        os.makedirs(os.path.dirname(p), mode=0o700, exist_ok=True)
        if os.path.exists(p): os.remove(p)
        with open(p, 'wb') as f: f.write(data)
        os.chmod(p, 0o400)
        print(f'copied {rel} ({len(data)} bytes, read-only)')

if __name__ == '__main__':
    if len(sys.argv) < 2: sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(os.path.abspath(__file__)), 'private_nand'))
