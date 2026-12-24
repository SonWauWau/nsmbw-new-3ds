#!/bin/sh
# x86 instructions of the GX thread per retrace (map / 1-1), top functions. tools/prof_gx.sh TAG   -> build/ripgx_{map,lvl}_TAG.*
# Host only and without the citro3d backend: for before/after comparisons of wii_gx.c, not a 3DS number.
cd "$(dirname "$0")/.." || exit 1
T=${1:-x}
r(){ n=$1_$T; shift; rm -rf build/saves_g$n; cp -r private_saves build/saves_g$n
  timeout 100 build/launcher_prof2/wii_launcher main.dol --disc private_disc --rels private_rels --nand private_nand --saves build/saves_g$n --turbo --timeout 90 --gx-null --gx-thread --ax-thread --wg-fast --prof-rip build/ripgx_$n.txt --prof-rip-instr 10007 --prof-rip-gx "$@" > build/ripgx_$n.log 2>&1
  rm -rf build/saves_g$n; python3 tools/prof_rip.py build/launcher_prof2/wii_launcher build/ripgx_$n.txt --top 200 > build/ripgx_$n.sym; }
r map --press "A@300-1250/90" --stop-at-retrace 6000 --prof-rip-from 3000 &
r lvl --press "A@300-1250/90,DOWN@1700:10,2@1900-2300/120,DOWN@2420:30,2@2560-2800/80,DOWN@2960-15900/200:180,2@2990-15900/90:25" --stop-at-retrace 7000 --prof-rip-from 4000 & wait
for x in map lvl; do awk -v x=$x_$x -v t=$T 'NR==1{printf "%s %s: %.2f M instructions per retrace\n", x, t, $1*10007/3000/1e6}' build/ripgx_${x}_$T.sym; done
