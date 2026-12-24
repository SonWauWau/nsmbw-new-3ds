#!/usr/bin/env python3
"""Game frames per second by scene of scripted 3DS runs (build/3ds_log_NAME.txt): tools/scene_rate.py NAME ...
A game frame = two GXDrawDones ("draws/s"); retraces/s alone can hide lost frames. Averages are over time, not over lines."""
import re, sys
SC = {"worldSelectMapGuide": "map", "preGame": "pre-game", "timeUpinCorse": "level"}
for n in sys.argv[1:]:
    marks, rows = [(0, "title + menus")], []
    for l in open(f"build/3ds_log_{n}.txt", errors="replace"):
        m = re.match(r"stage \d+ \((\w+)\) at retrace (\d+)", l)
        if m: marks.append((int(m[2]), SC.get(m[1], m[1])))
        m = re.search(r"retrace (\d+) t .*? s: ([\d.]+) vi/s ([\d.]+) draws/s", l)
        if m and float(m[2]) > 0: rows.append((int(m[1]), float(m[2]), float(m[3])))
    print(n)
    for i, (a, name) in enumerate(marks):
        b = marks[i + 1][0] if i + 1 < len(marks) else 1 << 30
        r = [x for x in rows if x[0] >= a + 60 and x[0] <= b]
        if not r: continue
        prev = {x[0]: (rows[k - 1][0] if k else 0) for k, x in enumerate(rows)}
        t = sum((x[0] - prev[x[0]]) / x[1] for x in r)
        g = sum((x[0] - prev[x[0]]) / x[1] * x[2] / 2 for x in r)
        v = sum(x[0] - prev[x[0]] for x in r)
        print(f"  {name:14s} {g / t:5.1f} game frames/s, slowest {min(x[2] / 2 for x in r):5.1f}, retraces/s {v / t:5.1f}  ({t:.0f} s)")
