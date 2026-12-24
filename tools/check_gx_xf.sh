#!/bin/sh
# GPU vertex transform (gx_xf.v.pica) on wauwau's GX dumps: PRIVATE game data (build/gx_<name>.bin + build/ram_<name>.bin);
# the pictures stay in build/xfc/, never shared. Per dump and chosen EFB->XFB copy the software PICA model draws the picture
# from the CPU transform (gx_replay --copy K) and from the shader run by the host PICA model (--xf), both through its general
# path (--no-fold) and as the 3DS draws (short paths, runs off screen left out):
#  1. pictures: pixels differing by more than 8 in a channel are grouped into 8-connected spots. Rounding (an ulp moves an edge
#     or a texel boundary) gives scattered spots of a few pixels (world map d150: ~360 spots, largest 9 px, 0.17% of the
#     picture); a wrong triangle or object is one big spot. Fails: a spot over SPOT pixels (default 32) or more than 1% of the
#     picture differing;
#  2. every vertex of that frame against the CPU path's (positions, colours, texcoords), no run wrongly left out as off screen;
#  3. FULL=1: also every vertex of every run of the whole dump (gx_replay --null 64 --xf --xf-check; d150 ~11 min).
#   tools/check_gx_xf.sh [dump ...]     (default: fs sp l3 zb d150, those present); JOBS=6 pictures at a time
# What it does NOT check: the PICA itself (the host model follows Azahar's interpreter, float32; hardware is float24).
cd "$(dirname "$0")/.." || exit 1
R=build/gx_replay; SH=build/gx_xf.shbin; O=build/xfc; SPOT=${SPOT:-32}
if [ "$1" = --one ]; then                       # one picture: dump, copy
  d=$2; k=$3; c=$O/${d}_${k}_cpu.ppm; fail=0
  $R build/gx_$d.bin build/ram_$d.bin $c --copy $k >$O/${d}_${k}_cpu.log 2>&1 || { echo "FAIL: $d copy $k (CPU path)"; exit 1; }
  for how in general short; do
    x=$O/${d}_${k}_$how.ppm; l=$O/${d}_${k}_$how.log
    [ $how = general ] && a=--no-fold || a=--boxes
    $R build/gx_$d.bin build/ram_$d.bin $x --copy $k --xf $SH --xf-check $a >$l 2>&1 || { echo "FAIL: $d copy $k ($how path)"; fail=1; continue; }
    grep -q '^xf hardware rules (layout 0): 0 shader, 0 stride, 0 not finite$' $l || { echo "FAIL: $d copy $k: $(grep '^xf hardware rules' $l)"; fail=1; }
    v=$(grep "^xf check:" $l | sed 's/.*runs; //')
    echo "$v" | grep -q '(0 over 1e-4), color 0 differ.*(0 over 1e-4)' && grep -q '^xf off screen.* 0 wrongly; 0 boxes do not hold their vertices$' $l || { echo "FAIL: $d copy $k, $how path: vertices: $v; $(grep '^xf off screen' $l)"; fail=1; }
    [ $how = general ] || grep -q '^xf short path check: .*, 0 over 0.03$' $l || { echo "FAIL: $d copy $k: $(grep '^xf short path check' $l)"; fail=1; }
    r=$(python3 -c '
import sys
a = open(sys.argv[1], "rb").read().split(b"\n", 3); b = open(sys.argv[2], "rb").read().split(b"\n", 3)
if a[:3] != b[:3]: print("-1 0 0 size"); sys.exit()
w = int(a[1].split()[0]); pa, pb = a[3], b[3]
bad = {i // 3 for i in range(0, len(pa), 3) if max(abs(pa[i] - pb[i]), abs(pa[i + 1] - pb[i + 1]), abs(pa[i + 2] - pb[i + 2])) > 8}
seen, big, spots = set(), 0, 0
for p in bad:
    if p in seen: continue
    st, n = [p], 0; seen.add(p); spots += 1
    while st:
        q = st.pop(); n += 1
        for dy in (-w, 0, w):
            for dx in (-1, 0, 1):
                r = q + dy + dx
                if r in bad and r not in seen and abs(r % w - q % w) <= 1: seen.add(r); st.append(r)
    big = max(big, n)
print(len(bad), spots, big, len(pa) // 3)' $c $x)
    set -- $r
    if [ "$1" -ge 0 ] && [ "$3" -le "$SPOT" ] && [ $(( $1 * 100 )) -le "$4" ]; then echo "ok: $d copy $k, $how path: $1 pixels differ in $2 spots (largest $3); $(sed -n 's/^xf shader: .* vertices, \(.*\) shader instructions per vertex.*/\1 instructions a vertex/p' $l), $(sed -n 's/^xf off screen by their box: .*(\(.*\)), 0 wrongly.*/\1 of the vertices left out/p' $l); $v"
    else echo "FAIL: $d copy $k, $how path: $1 pixels differ in $2 spots (largest $3, limit $SPOT; picture $4 pixels); $v"; fail=1; fi
  done
  exit $fail
fi
mkdir -p $O
sh tools/build_gx_replay.sh >/dev/null || exit 1
. ./devkit_env.sh >/dev/null 2>&1
"$DEVKITPRO/tools/bin/picasso" -o $SH 3ds/launcher/source/gx_xf.v.pica || exit 1
copies() { case $1 in fs) echo "300 700 1000 1460";; sp) echo "200 600 1150";; l3) echo "600 1500 2590";;
                      zb) echo "100 1500 3550";; d150) echo "150 4000 8940";; l1) echo "5958";; *) echo "-1";; esac; }
fail=0
for d in ${*:-fs sp l3 zb d150}; do
  [ -f build/gx_$d.bin ] && [ -f build/ram_$d.bin ] || { echo "skip $d: no dump" >&2; continue; }
  for k in $(copies $d); do echo "--one $d $k"; done
done | xargs -P "${JOBS:-6}" -L 1 sh tools/check_gx_xf.sh || fail=1
if [ -n "$FULL" ]; then for d in ${*:-fs sp l3 zb d150}; do
  [ -f build/gx_$d.bin ] && [ -f build/ram_$d.bin ] || continue
  l=$($R build/gx_$d.bin build/ram_$d.bin /dev/null --null 64 --xf $SH --xf-check 2>&1 | grep "^xf check:")
  echo "$l" | grep -q "(0 over 1e-4), color 0 differ.*(0 over 1e-4)" && echo "ok: $d every vertex: $l" || { echo "FAIL: $d every vertex: $l"; fail=1; }
done; fi
[ $fail = 0 ] && echo "GPU transform dump checks passed" || echo "GPU transform dump checks FAILED"
exit $fail
