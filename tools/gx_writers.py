#!/usr/bin/env python3
"""Names the call chains of wii_launcher --gx-writers FILE (wii_gx_writers.h).
usage: tools/gx_writers.py LAUNCHER FILE [--depth N] [--by leaf|root]
Lines: kind, stores, windows (GXDrawDone to GXDrawDone) with one, first retrace, earliest position in a window, chain."""
import bisect, collections, re, subprocess, sys

def load(launcher, path):
    syms = []
    for l in subprocess.run(["nm", "-C", launcher], capture_output=True, text=True, check=True).stdout.splitlines():
        m = re.match(r"([0-9a-f]+) [tTwW] (.*)", l)
        if m: syms.append((int(m[1], 16), re.sub(r"\(.*", "", m[2]).replace("__imp__", "")))
    syms.sort()
    lines = open(path).read().splitlines()
    anchor = int(lines[0].split()[1], 16)
    a0 = next(a for a, n in syms if n == "wii_launcher_main")
    keys = [a for a, _ in syms]
    def name(x):
        i = bisect.bisect_right(keys, x - anchor + a0) - 1
        return syms[i][1] if i >= 0 else "?"
    out = []
    for l in lines[2:]:
        h, c = l.split("|")
        k, n, w, fw, fr, mo, ad = h.split()          # drawdone lines: calls, mean stream bytes since the one before
        ch = [name(int(x, 16) - (1 if i else 0)) for i, x in enumerate(c.split())]
        out.append((k, int(n), int(w), int(fr), int(mo), ad, ch))
    return lines[1], out

def main():
    a = sys.argv[1:]; depth = 9
    if "--depth" in a: i = a.index("--depth"); depth = int(a[i + 1]); del a[i:i + 2]
    head, rows = load(*a)
    print(head)
    g = collections.OrderedDict()
    for k, n, w, fr, mo, ad, ch in rows:
        ch = [c for i, c in enumerate(ch) if not i or c != ch[i - 1]]
        e = g.setdefault((k, tuple(ch[:depth])), [0, 0, 1 << 30, 1 << 30, ad])
        e[0] += n; e[1] = max(e[1], w); e[2] = min(e[2], fr)
        if mo < e[3]: e[3], e[4] = mo, ad
    for (k, ch), e in sorted(g.items(), key=lambda x: -x[1][1]):
        print("%-7s %9d in %5d from %5d order %6d %s  %s" % (k, *e, " < ".join(ch)))
if __name__ == "__main__": main()
