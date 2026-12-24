#!/usr/bin/env python3
"""Counts per draw: TEV stages, distinct texture maps, indirect stages, split at EFB->XFB copy SPLIT.
usage: python3 gx_tevstats.py gx_dump.bin ram.bin SPLIT   (no rasterizing; ~10 min for 2.6k frames)
Feasibility numbers for the citro3d backend (3DS: 6 combiner stages, 3 texture units from memory)."""
import sys, collections
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.abspath(__file__)))
import gx_render as G
dump, ram, split = sys.argv[1], sys.argv[2], int(sys.argv[3])
class S(G.GP):
    def draw(self, prim, rd, buf, o, count):
        gen = self.bp[0x00]
        ns = ((gen >> 10) & 15) + 1
        maps = set()
        for st in range(ns):
            order = self.bp[0x28 + st // 2] >> (12 * (st & 1))
            if (order >> 6) & 1: maps.add(order & 7)
        key = ns, len(maps), (gen >> 16) & 7
        part = 'course' if self.xfb_copies >= split else 'menus/map'
        self.c[part][key] += 1
    def efb_copy(self, v):                       # count only: never store frames, keep counting draws
        before = self.xfb_copies
        self.drawing = False; G.GP.efb_copy(self, v); self.drawing = True
        if self.xfb_copies != before: self.frames_seen['course' if before >= split else 'menus/map'] += 1
d = G.Dump(open(dump, 'rb').read(), allow_truncated_tail=True)
g = S(G.Ram(ram), d.lists); g.c = collections.defaultdict(collections.Counter); g.drawing = True; g.targets = set(); g.frames_seen = collections.Counter()
g.run(b''.join(b for t, _, _, b in d.records if t == 1))
for part, c in g.c.items():
    n = sum(c.values()); over = sum(v for k, v in c.items() if k[0] > 6)
    print(f'{part}: {n} draws, max TEV stages {max(k[0] for k in c)}, draws with >6 stages: {over} ({100*over/n:.2f}%), with indirect: {sum(v for k,v in c.items() if k[2])}, with >3 textures: {sum(v for k,v in c.items() if k[1] > 3)}, frames {g.frames_seen[part]}, draws/frame {n / max(1, g.frames_seen[part]):.0f}')
    for k, v in sorted(c.items(), key=lambda kv: -kv[1])[:12]: print(f'   stages {k[0]:2d} texmaps {k[1]} ind {k[2]}: {v}')
