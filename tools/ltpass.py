import sys
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.dirname(__import__('os').path.abspath(__file__))))
import gx_render as G, numpy as np
frame = int(sys.argv[3]); n_copies = [0]
class P(G.GP):
    def draw(self, prim, rd, buf, o, count):
        if self.xfb_copies != frame or n_copies[0] > 2: return
        xf, bp = self.xf, self.bp
        vs = self.read_vertices(rd, buf, o, count)
        tr = self.transform(vs)
        st = self.pixel_state()
        print(f'  draw prim {prim:02X} n {count} chans {[hex(xf[0x100E+i]) for i in range(4)]} ncol {xf[0x1009]&3} ntex {xf[0x103F]&15} texgen0 {xf[0x1040]:05X} stages {len(st["stages"])} amb {xf[0x100A]:08X} mat {xf[0x100C]:08X}')
        if (bp[0] >> 16) & 7:
            print('       IND: nind', (bp[0] >> 16) & 7, 'iref', hex(bp[0x27]), 'ss', hex(bp[0x25]), hex(bp[0x26]), 'cmd', [hex(bp[0x10 + i]) for i in range(len(st['stages']))], 'mtx', [hex(bp[0x06 + i]) for i in range(9)])
        if xf[0x103F] & 15:
            print('       wrap/filter m0', [hex(bp[0x80 + i]) for i in range(4)], 'img0', [hex(bp[0x88 + i]) for i in range(4)], 'tm idx', [v_['tm'][0] for v_ in vs[:1]], 'vtx tex0', [v_['tex'][0] for v_ in vs], 'mtx', np.round(self.mtx(vs[0]['tm'][0], 2), 3).tolist())
        for s in st['stages']: print('      ', {k: s[k] for k in ('texmap','texcoord','texen','chan','cenv','aenv','kc','ka')})
        for v, t in list(zip(vs, tr))[:4]:
            if t: print(f'      pos {np.round(v["pos"],2)} nrm {np.round(v["nrm"],2)} col {v["col"]} -> xy {round(t[0],1)},{round(t[1],1)} cols {t[4]} tex {[tuple(np.round(c,2)) for c in t[5]]}')
    def efb_copy(self, v):
        if self.xfb_copies == frame and not (v >> 14) & 1 and n_copies[0] <= 2:
            tl, wh = self.bp[0x49], self.bp[0x4A]
            print(f'COPY {n_copies[0]} src {tl & 0x3FF},{(tl>>10)&0x3FF} size {(wh&0x3FF)+1}x{((wh>>10)&0x3FF)+1} -> {(self.bp[0x4B]&0xFFFFFF)<<5:08X} fmt bits {v:06X}')
            n_copies[0] += 1
        self.drawing = False; G.GP.efb_copy(self, v); self.drawing = True
d = G.Dump(open(sys.argv[1], 'rb').read(), allow_truncated_tail=True)
g = P(G.Ram(sys.argv[2]), d.lists); g.drawing = True; g.targets = set()
g.run(b''.join(b for t, _, _, b in d.records if t == 1))
