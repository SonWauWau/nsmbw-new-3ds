#!/usr/bin/env python3
"""Independent REL builder + relocator. Builds two modules that import each other and main.dol,
covers every relocation type, then checks rel_prelink's output byte for byte, plus error cases."""
import os, re, struct, subprocess, sys, tempfile
B = '/tmp/rel_prelink'
OK = 0; BAD = 0
def check(c, msg):
    global OK, BAD
    if c: OK += 1
    else: BAD += 1; print('FAIL', msg)

class Rel:
    def __init__(s, mid, version, sections, bss_size, bss_align=32, align=32):
        s.id, s.ver, s.secs, s.bss_size, s.bss_align, s.align = mid, version, sections, bss_size, bss_align, align
        s.imports = []          # (module, [(delta,type,section,addend)])
        s.prolog = s.epilog = s.unresolved = (0, 0)
    def build(s, corrupt=None):
        hdr = {1: 0x40, 2: 0x48, 3: 0x4C}.get(s.ver, 0x4C)
        n = len(s.secs)
        sect_off = hdr
        cur = sect_off + 8 * n
        offsets = []
        body = b''
        for kind, data in s.secs:
            if kind in ('empty', 'bss'): offsets.append(0); continue
            cur = (cur + 31) & ~31
            pad = cur - (sect_off + 8 * n) - len(body)
            body += b'\0' * pad
            offsets.append(cur); body += data; cur += len(data)
        imp_off = (sect_off + 8 * n + len(body) + 3) & ~3
        body += b'\0' * (imp_off - (sect_off + 8 * n) - len(body))
        imp_size = 8 * len(s.imports)
        rel_start = imp_off + imp_size
        rels = b''; imp = b''
        for mod, lst in s.imports:
            imp += struct.pack('>II', mod, rel_start + len(rels))
            for d, t, sec, add in lst: rels += struct.pack('>HBBI', d, t, sec, add)
        if corrupt == 'truncate_relocs': rels = rels[:-8]
        st = b''
        for (kind, data), off in zip(s.secs, offsets):
            size = 0 if kind == 'empty' else (data if kind == 'bss' else len(data))
            st += struct.pack('>II', off | (1 if kind == 'code' else 0), size)
        h = struct.pack('>IIIIIIIIIIII', s.id, 0, 0, n, sect_off, 0, 0, s.ver, s.bss_size, rel_start, imp_off, imp_size)
        h += bytes([s.prolog[0], s.epilog[0], s.unresolved[0], 0]) + struct.pack('>III', s.prolog[1], s.epilog[1], s.unresolved[1])
        if s.ver >= 2: h += struct.pack('>II', s.align, s.bss_align)
        if s.ver >= 3: h += struct.pack('>I', 0)
        return h + st + body + imp + rels, offsets

def layout(rel, offsets, load, bss):
    addr = []; b = bss
    for (kind, data), off in zip(rel.secs, offsets):
        if kind == 'bss':
            b = (b + 31) & ~31; addr.append(b); b += data
        elif kind == 'empty': addr.append(0)
        else: addr.append(load + off)
    return addr

def relocate(img, rel, offsets, addrs, all_addrs):
    img = bytearray(img)
    for mod, lst in rel.imports:
        cur = None; pos = 0
        for d, t, sec, add in lst:
            if t == 203: break
            if t == 202: cur = sec; pos = 0; continue
            pos += d
            if t in (0, 201, 204): continue
            S = add if mod == 0 else all_addrs[mod][sec] + add
            A = addrs[cur] + pos
            o = offsets[cur] + pos
            w32 = int.from_bytes(img[o:o+4], 'big')
            if t == 1: img[o:o+4] = S.to_bytes(4, 'big')
            elif t == 2: img[o:o+4] = ((w32 & ~0x03FFFFFC) | (S & 0x03FFFFFC)).to_bytes(4, 'big')
            elif t == 3: img[o:o+2] = (S & 0xFFFF).to_bytes(2, 'big')
            elif t == 4: img[o:o+2] = (S & 0xFFFF).to_bytes(2, 'big')
            elif t == 5: img[o:o+2] = ((S >> 16) & 0xFFFF).to_bytes(2, 'big')
            elif t == 6: img[o:o+2] = (((S + 0x8000) >> 16) & 0xFFFF).to_bytes(2, 'big')
            elif t in (7, 8, 9): img[o:o+4] = ((w32 & ~0xFFFC) | (S & 0xFFFC)).to_bytes(4, 'big')
            elif t == 10: img[o:o+4] = ((w32 & ~0x03FFFFFC) | ((S - A) & 0x03FFFFFC)).to_bytes(4, 'big')
            elif t in (11, 12, 13): img[o:o+4] = ((w32 & ~0xFFFC) | ((S - A) & 0xFFFC)).to_bytes(4, 'big')
    return bytes(img)

def text(n, plant):
    b = bytearray(n)
    for off, word in plant.items(): b[off:off+4] = word.to_bytes(4, 'big')
    return bytes(b)

DOL_FN = 0x80004000
# ---------- module 1 (v3) ----------
t1 = text(0x200, {0x10: 0x48000001, 0x30: 0x40820000, 0x50: 0x48000001, 0x60: 0x48000001, 0x68: 0x3C600000,
                  0x6C: 0x38630000, 0x70: 0x40820002, 0x74: 0x38800000, 0x78: 0x48000003, 0x80: 0x4E800020,
                  0x20: 0x3C800000, 0x24: 0x38840000, 0x90: 0x48000001, 0x94: 0x48000001})
d1 = bytes((i * 7) & 0xFF for i in range(0x12000))
m1 = Rel(1, 3, [('empty', b''), ('code', t1), ('data', d1), ('bss', 0x100)], 0x100)
m1.prolog = (1, 0x80); m1.epilog = (1, 0x84); m1.unresolved = (1, 0x88)
m1.imports = [
  (1, [(0, 202, 1, 0), (0x10, 10, 1, 0x80), (0x12, 6, 2, 0x11000), (0x4, 4, 2, 0x11000), (0xA, 11, 1, 0x40),
       (0x60, 10, 1, 0x1FC),
       (0, 202, 2, 0), (8, 1, 3, 0x10), (0xFFF8, 201, 0, 0), (0x1000, 1, 1, 0x4), (8, 5, 2, 0), (4, 0, 0, 0), (4, 1, 2, 0x11FF0),
       (0, 203, 0, 0)]),
  (2, [(0, 202, 1, 0), (0x50, 10, 1, 0x20), (0, 202, 2, 0), (0x20, 1, 2, 0x8), (0, 203, 0, 0)]),
  (0, [(0, 202, 1, 0), (0x60, 10, 0, DOL_FN), (0xA, 6, 0, 0x8034F678), (4, 4, 0, 0x8034F678), (2, 7, 0, 0x1000),
       (6, 3, 0, 0x7FF0), (2, 2, 0, 0x00100000), (0x18, 10, 0, DOL_FN), (0, 203, 0, 0)]),
]
# ---------- module 2 (v1, no align fields) ----------
t2 = text(0x100, {0x10: 0x48000001, 0x20: 0x48000001})
m2 = Rel(2, 1, [('empty', b''), ('code', t2), ('bss', 0x40)], 0x40)
m2.imports = [(1, [(0, 202, 1, 0), (0, 1, 2, 0x10), (0x20, 10, 1, 0x100), (0, 203, 0, 0)]),
              (0, [(0, 202, 1, 0), (0x10, 10, 0, DOL_FN), (0, 203, 0, 0)])]

def run_prelink(mods, place, d):
    paths = {}
    lay = ''
    for m in mods:
        data, offs = m.build()
        p = os.path.join(d, 'm%d.rel' % m.id); open(p, 'wb').write(data); paths[m.id] = (data, offs)
        lay += '%d %s 0x%08X 0x%08X\n' % (m.id, p, place[m.id][0], place[m.id][1])
    open(os.path.join(d, 'layout.txt'), 'w').write(lay)
    r = subprocess.run([B, os.path.join(d, 'layout.txt'), d], capture_output=True, text=True)
    return r, paths

with tempfile.TemporaryDirectory() as d:
    place = {1: (0x80800000, 0x80A00000), 2: (0x80900000, 0x80A10000)}
    r, paths = run_prelink([m1, m2], place, d)
    check(r.returncode == 0, 'prelink ok: ' + r.stderr)
    all_addrs = {m.id: layout(m, paths[m.id][1], *place[m.id]) for m in (m1, m2)}
    for m in (m1, m2):
        data, offs = paths[m.id]
        want = relocate(data, m, offs, all_addrs[m.id], all_addrs)
        got = open(os.path.join(d, '%d.linked.bin' % m.id), 'rb').read()
        check(got == want, 'module %d bytes match' % m.id)
        diff = sum(1 for a, b in zip(got, data) if a != b)
        check(diff > 0, 'module %d actually changed (%d bytes)' % (m.id, diff))
    # spot checks with hand-computed values, independent of the python relocator
    got1 = open(os.path.join(d, '1.linked.bin'), 'rb').read(); o1 = paths[1][1]
    def w(off): return int.from_bytes(got1[o1[1] + off:o1[1] + off + 4], 'big')
    def h(off): return int.from_bytes(got1[o1[1] + off:o1[1] + off + 2], 'big')
    text1 = 0x80800000 + o1[1]; data1 = 0x80800000 + o1[2]
    check(w(0x10) == 0x48000001 | (0x70), 'bl +0x70 inside module')                       # 0x80 - 0x10
    check(h(0x22) == ((data1 + 0x11000 + 0x8000) >> 16) & 0xFFFF and h(0x26) == (data1 + 0x11000) & 0xFFFF, 'lis/addi to own data')
    check(w(0x60) == 0x48000001 | ((DOL_FN - (text1 + 0x60)) & 0x03FFFFFC), 'bl back into main.dol')
    check(h(0x6A) == 0x8035 and h(0x6E) == 0xF678, 'HA carry: 0x8034F678 -> lis 0x8035, addi 0xF678')
    check(w(0x70) == 0x40821002, 'ADDR14 absolute')
    check(h(0x76) == 0x7FF0, 'ADDR16')
    check(w(0x78) == 0x48100003, 'ADDR24 absolute bla')
    t2addr = 0x80900000 + paths[2][1][1]
    check(w(0x50) == 0x48000001 | ((t2addr + 0x20 - (text1 + 0x50)) & 0x03FFFFFC), 'bl into module 2')
    dd = lambda off: int.from_bytes(got1[o1[2] + off:o1[2] + off + 4], 'big')
    check(dd(0x8) == 0x80A00000 + 0x10, 'ADDR32 to own bss')
    check(dd(0x11000) == text1 + 4, 'ADDR32 after NOP-accumulated 0x10000 gap')
    check(dd(0x20) == 0x80A10000 + 0x8, 'ADDR32 to module 2 bss')
    check(int.from_bytes(got1[o1[2] + 0x11008:o1[2] + 0x1100A], 'big') == data1 >> 16, 'ADDR16_HI')
    check(dd(0x11010) == data1 + 0x11FF0, 'NONE still advances the offset')
    toml = open(os.path.join(d, 'modules.toml')).read()
    check('prolog = 0x%08X' % (text1 + 0x80) in toml and 'unresolved = 0x%08X' % (text1 + 0x88) in toml, 'prolog/unresolved addresses')
    check(toml.count('kind = "code"') == 2 and toml.count('kind = "bss"') == 2, 'section kinds')
    check(re.search(r'id = 1\n.*\n.*\nload_address = 0x80800000', toml) is not None, 'module 1 entry')

# ---------- failure cases: each must be rejected with the right message ----------
def expect_fail(label, mods, place, needle, corrupt=None):
    with tempfile.TemporaryDirectory() as d:
        lay = ''
        for m in mods:
            data, _ = m.build(corrupt if m is mods[0] else None)
            p = os.path.join(d, 'm%d.rel' % m.id); open(p, 'wb').write(data)
            lay += '%d %s 0x%08X 0x%08X\n' % (m.id, p, place[m.id][0], place[m.id][1])
        open(os.path.join(d, 'layout.txt'), 'w').write(lay)
        r = subprocess.run([B, os.path.join(d, 'layout.txt'), d], capture_output=True, text=True)
        check(r.returncode != 0 and needle in r.stderr, '%s -> expected "%s", got rc=%d %s' % (label, needle, r.returncode, r.stderr.strip()))

import copy
place = {1: (0x80800000, 0x80A00000), 2: (0x80900000, 0x80A10000)}
far = {1: (0x92000000, 0x80A00000), 2: (0x80900000, 0x80A10000)}
expect_fail('REL24 out of range', [m1, m2], far, 'does not fit')
x = copy.deepcopy(m1); x.imports[0][1].insert(1, (0x300, 1, 1, 0)); expect_fail('past section end', [x, m2], place, 'outside section')
x = copy.deepcopy(m1); x.imports.append((7, [(0, 202, 1, 0), (4, 1, 1, 0), (0, 203, 0, 0)])); expect_fail('unknown module', [x, m2], place, 'unknown module')
x = copy.deepcopy(m1); x.imports[0][1][0] = (0, 202, 3, 0); expect_fail('patch bss', [x, m2], place, 'invalid or bss')
expect_fail('no END', [m1, m2], place, 'runs past end', corrupt='truncate_relocs')
x = copy.deepcopy(m1); x.imports[0][1].insert(1, (4, 50, 1, 0)); expect_fail('unknown type', [x, m2], place, 'unsupported relocation type')
x = copy.deepcopy(m1); x.ver = 4; expect_fail('version', [x, m2], place, 'unsupported REL version')
expect_fail('overlap', [m1, m2], {1: (0x80800000, 0x80A00000), 2: (0x80800100, 0x80A10000)}, 'overlap')
x = copy.deepcopy(m2); x.id = 5
with tempfile.TemporaryDirectory() as d:
    p = os.path.join(d, 'x.rel'); open(p, 'wb').write(x.build()[0])
    open(os.path.join(d, 'l.txt'), 'w').write('2 %s 0x80900000 0x80A10000\n' % p)
    r = subprocess.run([B, os.path.join(d, 'l.txt'), d], capture_output=True, text=True)
    check(r.returncode != 0 and 'header id 5' in r.stderr, 'id mismatch')
expect_fail('misaligned load', [m1, m2], {1: (0x80800004, 0x80A00000), 2: (0x80900000, 0x80A10000)}, 'aligned')

# ---------- .rel.LZ input (Nintendo LZ77 type 0x11): same output as the plain module ----------
def lz11(data):
    """Greedy encoder (2/3/4-byte reference forms, small window): only for feeding rel_prelink's decoder."""
    out, i, n = bytearray([0x11, len(data) & 0xFF, (len(data) >> 8) & 0xFF, len(data) >> 16]), 0, len(data)
    while i < n:
        flag_at = len(out); out.append(0); flags = 0
        for bit in range(8):
            if i >= n: break
            best_len, best_d = 0, 0
            for d in range(1, min(i, 0x1000) + 1, 1 if i < 0x200 else 7):
                l = 0
                while i + l < n and l < 0x10110 and data[i + l] == data[i + l - d]: l += 1
                if l > best_len: best_len, best_d = l, d
            if best_len >= 3:
                flags |= 0x80 >> bit; d = best_d - 1
                if best_len <= 0x10:
                    out += bytes([(best_len - 1) << 4 | d >> 8, d & 0xFF])
                elif best_len <= 0x110:
                    l = best_len - 0x11; out += bytes([l >> 4, (l & 0xF) << 4 | d >> 8, d & 0xFF])
                else:
                    l = best_len - 0x111; out += bytes([0x10 | l >> 12, (l >> 4) & 0xFF, (l & 0xF) << 4 | d >> 8, d & 0xFF])
                i += best_len
            else:
                out.append(data[i]); i += 1
        out[flag_at] = flags
    return bytes(out)

with tempfile.TemporaryDirectory() as d:
    place = {1: (0x80800000, 0x80A00000), 2: (0x80900000, 0x80A10000)}
    r, paths = run_prelink([m1, m2], place, d)
    plain = {i: open(os.path.join(d, '%d.linked.bin' % i), 'rb').read() for i in (1, 2)}
    toml_plain = open(os.path.join(d, 'modules.toml')).read()
    data1 = paths[1][0]
    enc = lz11(data1)
    check(len(enc) < len(data1) and any(b & 0x80 for b in enc[4:]), 'LZ test stream uses back references')
    open(os.path.join(d, 'm1.rel.LZ'), 'wb').write(enc)
    lay = '1 %s 0x%08X 0x%08X\n2 %s 0x%08X 0x%08X\n' % (os.path.join(d, 'm1.rel.LZ'), *place[1], os.path.join(d, 'm2.rel'), *place[2])
    open(os.path.join(d, 'lz.txt'), 'w').write(lay)
    os.makedirs(os.path.join(d, 'lz'))
    r = subprocess.run([B, os.path.join(d, 'lz.txt'), os.path.join(d, 'lz')], capture_output=True, text=True)
    check(r.returncode == 0, 'prelink from .rel.LZ: ' + r.stderr)
    for i in (1, 2):
        p2 = os.path.join(d, 'lz', '%d.linked.bin' % i)
        check(os.path.exists(p2) and open(p2, 'rb').read() == plain[i], 'module %d from LZ input identical to plain input' % i)
    p1 = os.path.join(d, 'lz', '1.rel')
    check(os.path.exists(p1) and open(p1, 'rb').read() == data1, 'decompressed module written as 1.rel')
    check(not os.path.exists(os.path.join(d, 'lz', '2.rel')), 'plain input: no .rel copy written')
    bad = bytearray(enc); bad[1] ^= 1                                 # declared size off by one
    open(os.path.join(d, 'm1.rel.LZ'), 'wb').write(bad)
    r = subprocess.run([B, os.path.join(d, 'lz.txt'), os.path.join(d, 'lz')], capture_output=True, text=True)
    check(r.returncode != 0 and 'm1.rel.LZ' in r.stderr, 'corrupt LZ refused: ' + r.stderr.strip())

# ---------- the real layout (wauwau's disc, skipped without it): every module in module RAM, reproducible ----------
HERE = os.path.dirname(os.path.abspath(__file__))
if os.path.exists(os.path.join(HERE, 'private_disc', 'files', 'rels')) and os.path.exists(os.path.join(HERE, 'rels_layout.txt')):
    import re
    with tempfile.TemporaryDirectory() as d:
        r = subprocess.run([B, 'rels_layout.txt', d], capture_output=True, text=True, cwd=HERE)
        check(r.returncode == 0, 'real prelink: ' + r.stderr)
        t = open(os.path.join(d, 'modules.toml')).read() if r.returncode == 0 else ''
        mods = re.findall(r'id = (\d+)\n.*?load_address = (0x[0-9A-F]+)\nimage_size = (0x[0-9A-F]+)\nbss_address = (0x[0-9A-F]+)\nbss_size = (0x[0-9A-F]+)', t, re.S)
        check(sorted(int(m[0]) for m in mods) == [1, 2, 3, 4], 'real layout: modules 1-4')
        for mid, load, size, bss, bsz in mods:
            load, size, bss, bsz = (int(x, 16) for x in (load, size, bss, bsz))
            check(0x81800000 <= load and load + size <= 0x81E00000 and 0x81800000 <= bss and bss + bsz <= 0x81E00000,
                  'module %s inside module RAM 0x81800000-0x81DFFFFF' % mid)
            check(load + size <= 0x80004000 + 0x2000000, 'module %s code within REL24 range of main.dol' % mid)
        same = all(open(os.path.join(d, f), 'rb').read() == open(os.path.join(HERE, 'private_rels', f), 'rb').read()
                   for f in os.listdir(d)) if os.path.isdir(os.path.join(HERE, 'private_rels')) else True
        check(same, 'private_rels/ matches a fresh prelink of rels_layout.txt (rerun: build/rel_prelink rels_layout.txt private_rels)')
        print('real layout: %d modules prelinked' % len(mods))
else:
    print('real layout: SKIPPED (no private_disc)')
print('rel tests: %d passed, %d failed' % (OK, BAD))
sys.exit(1 if BAD else 0)
