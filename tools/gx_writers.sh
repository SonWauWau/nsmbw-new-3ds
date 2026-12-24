#!/bin/sh
# Who stores into data the GX thread has read, if the game did not wait in GXDrawDone (host, his game files). tools/gx_writers.sh KEEP [TAG]
#   -> build/wr_{map,lvl}_TAG.sym (tools/gx_writers.py); KEEP = GXDrawDones the data stays protected (the game calls 2 a frame)
cd "$(dirname "$0")/.." || exit 1
K=${1:-2}; T=${2:-$K}
r(){ n=wr_$1_$T; shift; rm -rf build/saves_c$n; cp -r private_saves build/saves_c$n
  timeout 170 build/launcher_prof2/wii_launcher main.dol --disc private_disc --rels private_rels --nand private_nand --saves build/saves_c$n --turbo --timeout 160 --gx-null --gx-thread --wg-fast --gx-writers build/$n.txt --gx-writers-keep $K "$@" > build/$n.log 2>&1; echo "$n exit $?"
  rm -rf build/saves_c$n; python3 tools/gx_writers.py build/launcher_prof2/wii_launcher build/$n.txt --depth 14 > build/$n.sym; }
r map --press "A@300-1250/90" --stop-at-retrace 5000 &
r lvl --press "A@300-1250/90,DOWN@1700:10,2@1900-2300/120,DOWN@2420:30,2@2560-2800/80,DOWN@2960-15900/200:180,2@2990-15900/90:25" --stop-at-retrace 7000 & wait
