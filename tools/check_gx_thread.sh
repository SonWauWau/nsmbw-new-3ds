#!/bin/sh
# GX thread mode vs serial on wauwau's GX dumps (build/gx_<name>.bin + build/ram_<name>.bin, private; pictures in
# build/gxt/, never shared): the same EFB->XFB copy drawn by the software PICA model from the plain replay and from
# the replay through wii_gxthread (gx_replay --thread: 1 MB ring; --thread-small: 4 KB ring = producer waits, pieces
# cut at the ring end) must be BYTE-IDENTICAL. Skips dumps that are not there.
cd "$(dirname "$0")/.." || exit 1
R=build/gx_replay; O=build/gxt
sh tools/build_gx_replay.sh >/dev/null || exit 1
mkdir -p $O
fail=0; n=0
for spec in "fs 700" "sp 600" "l3 1500" "l3 2590" "zb 1500" "d150 4000"; do
  set -- $spec; d=$1; k=$2
  [ -f build/gx_$d.bin ] && [ -f build/ram_$d.bin ] || { echo "skip $d: no dump"; continue; }
  $R build/gx_$d.bin build/ram_$d.bin $O/${d}_${k}_plain.ppm --copy $k >$O/${d}_${k}_plain.log 2>&1 || { echo "FAIL: $d copy $k plain replay"; fail=1; continue; }
  for m in thread thread-small; do
    $R build/gx_$d.bin build/ram_$d.bin $O/${d}_${k}_$m.ppm --copy $k --$m >$O/${d}_${k}_$m.log 2>&1 || { echo "FAIL: $d copy $k --$m"; fail=1; continue; }
    if cmp -s $O/${d}_${k}_plain.ppm $O/${d}_${k}_$m.ppm && [ -s $O/${d}_${k}_plain.ppm ]; then
      echo "ok: $d copy $k --$m identical ($(grep '^thread:' $O/${d}_${k}_$m.log | cut -c9-120))"; n=$((n+1))
    else echo "FAIL: $d copy $k --$m picture differs"; fail=1; fi
  done
done
[ $fail -eq 0 ] && echo "GX thread replay checks passed ($n)" || { echo "GX thread replay checks FAILED"; exit 1; }
