import sys
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.dirname(__import__('os').path.abspath(__file__))))
import gx_render as G, numpy as np
dump, ram, frame, px, py = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5])
class P(G.GP):
    def draw(self, prim, rd, buf, o, count):
        b = self.efb[py, px].copy()
        G.GP.draw(self, prim, rd, buf, o, count)
        a = self.efb[py, px]
        if not np.allclose(a, b):
            xf, bp = self.xf, self.bp
            gen = bp[0]; ns = ((gen >> 10) & 15) + 1; ntex = xf[0x103F] & 15
            tg = [f'{xf[0x1040+i]:05X}' for i in range(ntex)]
            st = self.pixel_state()
            print(f'draw -> {np.round(a*255).astype(int)} stages {ns} texgens {tg} chans {[hex(xf[0x100E+i]) for i in range(4)]} ncol {xf[0x1009]&3}')
            print('     blend', hex(bp[0x41]), 'alphacmp', hex(bp[0xF3]), 'zmode', hex(bp[0x40]), 'tex', [(m, hex(bp[0x88+m] if m<4 else 0), hex(bp[0x94+m] if m<4 else 0)) for m in range(3)])
            print('     texmtx rows', [ (v_tm) for v_tm in [xf[0x1018]] ], 'post', [hex(xf[0x1050+i]) for i in range(3)], 'dual', xf[0x1012]&1)
            print('     amb', hex(xf[0x100A]), 'mat', hex(xf[0x100C]), 'konst', np.round(np.array(self.konst())*255).astype(int).tolist())
            if not hasattr(self, 'dumped'):
                self.dumped = 1
                for mi in (1, 2):
                    im0, im3 = bp[0x88 + mi], bp[0x94 + mi]
                    w, h, f = (im0 & 0x3FF) + 1, ((im0 >> 10) & 0x3FF) + 1, (im0 >> 20) & 15
                    data = self.ram.read((im3 & 0xFFFFFF) << 5, G.tex_bytes(f, w, h))
                    img = G.decode_texture(data, f, w, h, None)
                    G.write_png(f'/home/user/wii_recomp/build/lightmap{mi}.png', (np.clip(img, 0, 1) * 255).astype(np.uint8).repeat(4, 0).repeat(4, 1))
                    print('     map', mi, w, h, f, 'center-top', np.round(img[0, w // 2] * 255).astype(int), 'center', np.round(img[h // 2, w // 2] * 255).astype(int))
            for pm in (3, 6): print('     post', pm, np.round(self.mtx(pm, 3, 0x500), 3).tolist())
            vs = self.read_vertices(rd, buf, o, min(count, 3))
            for vv in vs:
                tm = vv['tm'][1]; print('     nrm', np.round(vv['nrm'], 3), 'tm1 row', tm, np.round(self.mtx(tm, 3), 3).tolist())
            tr = self.transform(vs)
            for t_ in tr:
                if t_: print('     texcoords', [tuple(np.round(c, 3)) for c in t_[5]])
            for s in st['stages']:
                print('    ', {k: (v if not isinstance(v, np.ndarray) else '..') for k, v in s.items() if k not in ('tex',)})
d = G.Dump(open(dump, 'rb').read(), allow_truncated_tail=True)
g = P(G.Ram(ram), d.lists); g.targets = {frame}
g.run(b''.join(b for t, _, _, b in d.records if t == 1))
