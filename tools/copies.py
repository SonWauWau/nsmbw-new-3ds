import sys, collections
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.dirname(__import__('os').path.abspath(__file__))))
import gx_render as G
d = G.Dump(open(sys.argv[1], 'rb').read(), allow_truncated_tail=True)
last = {}; cnt = collections.Counter()
class P(G.GP):
    def efb_copy(self, v):
        if not (v >> 14) & 1:
            dst = (self.bp[0x4B] & 0xFFFFFF) << 5
            last[dst] = self.xfb_copies; cnt[dst] += 1
        G.GP.efb_copy(self, v)
g = P(G.Ram(sys.argv[2]), d.lists); g.targets = set()
g.run(b''.join(b for t, _, _, b in d.records if t == 1))
for dst, f in sorted(last.items(), key=lambda kv: -kv[1])[:20]: print(f'{dst:08X} copies {cnt[dst]} last in frame {f}')
