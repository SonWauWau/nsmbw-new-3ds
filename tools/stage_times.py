#!/usr/bin/env python3
"""stage_times.py LOG... - scripted run with --press-at (build/stage_args.txt), per log: seconds from the start to the map, map -> level chosen,
loading of the level (preGame.arc -> last level file), and vi/s (60 = full speed) in the scenes without their loading: average and the
slowest 60 retraces. Also: how many 60-retrace blocks of the whole run were below 50 / below 30 vi/s."""
import re, sys
for f in sys.argv[1:]:
    t = open(f, errors='replace').read()
    st = [(int(r), float(s)) for r, s in re.findall(r'^stage \d+ \(\S+\) at retrace (\d+), ([0-9.]+) s', t, re.M)]
    pt = [(int(a), float(b)) for a, b in re.findall(r'retrace (\d+) t ([0-9.]+) s:', t)]
    if len(st) < 3 or not pt: print(f'{f.split("/")[-1]:32s} only {len(st)} stages'); continue
    blocks = [(a, b, 60 * (b - a) / 60 / (y - x) if y > x else 0) for (a, x), (b, y) in zip(pt, pt[1:])]
    def scene(lo, hi):
        v = [(b - a, r) for a, b, r in blocks if a >= lo and b <= hi]
        return f'{sum(n for n, _ in v) / sum(n / r for n, r in v):5.1f} (slowest {min(r for _, r in v):4.1f})' if v else '   -'
    (r1, t1), (r2, t2), (r3, t3) = st[:3]
    print(f'{f.split("/")[-1]:32s} start->map files {t1:5.1f} s  map->level chosen {t2 - t1:5.1f} s  level loading {t3 - t2:5.2f} s | vi/s title+menus {scene(700, r1)}  map {scene(r1 + 180, r2)}  level {scene(r3 + 120, r3 + 1300)} | blocks < 50: {sum(r < 50 for *_, r in blocks)}, < 30: {sum(r < 30 for *_, r in blocks)} of {len(blocks)}')
