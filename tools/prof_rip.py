#!/usr/bin/env python3
"""Symbolize a --prof-rip file of the host launcher (wii_launcher.cpp, 2026-12-14).

  python3 tools/prof_rip.py BINARY RIPFILE [--top N] [--json OUT]

BINARY = the wii_launcher that wrote RIPFILE (PIE: the "anchor" line = runtime address of wii_launcher_main gives the
load offset). Prints self samples per symbol (sub_XXXXXXXX = recompiled guest function at that guest address), and a
split guest code / runtime helpers. Symbols come from `nm -C --defined-only` (needs binutils).
"""
import bisect, json, subprocess, sys


def load_syms(binary):
    out = subprocess.run(["nm", "-C", "--defined-only", binary], capture_output=True, text=True, check=True).stdout
    syms = []
    for line in out.splitlines():
        p = line.split(None, 2)
        if len(p) == 3 and p[1] in "tTwW":
            syms.append((int(p[0], 16), p[2]))
    syms.sort()
    return syms


def main():
    a = sys.argv[1:]
    top = 60
    js = None
    if "--top" in a:
        i = a.index("--top"); top = int(a[i + 1]); del a[i:i + 2]
    if "--json" in a:
        i = a.index("--json"); js = a[i + 1]; del a[i:i + 2]
    if len(a) != 2:
        print(__doc__); return 1
    binary, ripfile = a
    syms = load_syms(binary)
    addrs = [s[0] for s in syms]
    anchor_static = next(s[0] for s in syms if s[1].startswith("wii_launcher_main"))
    counts = {}
    total = 0
    with open(ripfile) as f:
        first = f.readline().split()
        assert first[0] == "anchor", "not a --prof-rip file"
        off = int(first[1], 16) - anchor_static
        for line in f:
            rip, n = line.split()
            r = int(rip, 16) - off
            n = int(n)
            total += n
            i = bisect.bisect_right(addrs, r) - 1
            name = syms[i][1] if i >= 0 else "?"
            counts[name] = counts.get(name, 0) + n
    if not total:
        print("no samples"); return 1
    guest = sum(n for k, n in counts.items() if k.startswith("sub_") or k.startswith(("__imp__sub_", "fast_sub_")) or k == "_xstart")
    print(f"{total} samples; recompiled guest functions {100.0 * guest / total:.1f}%, runtime / libraries {100.0 * (total - guest) / total:.1f}%")
    acc = 0
    for name, n in sorted(counts.items(), key=lambda kv: -kv[1])[:top]:
        acc += n
        print(f"{100.0 * n / total:6.2f}% {100.0 * acc / total:6.1f}%  {n:7d}  {name[:110]}")
    if js:
        with open(js, "w") as f:
            json.dump({"total": total, "counts": counts}, f)
    return 0


if __name__ == "__main__":
    sys.exit(main())
