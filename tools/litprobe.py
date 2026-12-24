import sys, collections
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.dirname(__import__('os').path.abspath(__file__))))
import gx_render as G
dump, ram, frame = sys.argv[1], sys.argv[2], int(sys.argv[3])
seen = collections.Counter(); gam = collections.Counter()
class P(G.GP):
    def draw(self, prim, rd, buf, o, count):
        if self.xfb_copies != frame: return
        xf = self.xf
        chans = tuple(xf[0x100E + i] for i in range(4))
        if not any(c & 2 for c in chans): return
        lights = []
        for c in chans:
            if c & 2:
                mask = ((c >> 2) & 15) | (((c >> 11) & 15) << 4)
                for l in range(8):
                    if mask >> l & 1: lights.append(l)
        ls = tuple(sorted(set(lights)))
        ld = tuple((f'{xf[0x600 + l*16 + 3]:08X}', tuple(round(self.xf_f(0x600 + l*16 + k), 2) for k in range(4, 16))) for l in ls)
        seen[(tuple(f'{c:04X}' for c in chans), f'amb {xf[0x100A]:08X}/{xf[0x100B]:08X}', f'mat {xf[0x100C]:08X}/{xf[0x100D]:08X}', ld)] += 1
    def efb_copy(self, v):
        if (v >> 14) & 1: gam[(v >> 7) & 3] += 1
        self.drawing = False; G.GP.efb_copy(self, v); self.drawing = True
d = G.Dump(open(dump, 'rb').read(), allow_truncated_tail=True)
g = P(G.Ram(ram), d.lists); g.drawing = True; g.targets = set()
g.run(b''.join(b for t, _, _, b in d.records if t == 1))
print('XFB copy gamma field counts:', dict(gam))
for k, v in seen.most_common(12):
    print(v, k[0], k[1], k[2])
    for l in k[3]: print('     light color', l[0], 'A', l[1][0:3], 'K', l[1][3:6], 'pos', l[1][6:9], 'dir', l[1][9:12])
