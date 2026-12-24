#!/bin/sh
# Level 1-4 under water (hardware run 10, CIA 40 on the 2DS, 2026-12-23: "indirect call to 0x800EDA10 ... exit 4"). The wave function
# sub_800ECAE0 has a jump table the analysis did not know. Two button scripts that crashed the old code within the level must now
# run to the end, and the wave function must have run (sampled), else this proves nothing. 1-4 stands in 1-1's place on a copy of the
# disc folder made of links (tools/disc_swap.py). Skipped without his game files / ppc_opt.
cd "$(dirname "$0")" || exit 1
for d in main.dol private_disc private_rels private_nand private_saves ppc_opt; do [ -e $d ] || { echo "SKIP: no $d"; exit 0; }; done
B=build/launcher_prof2
PPC=ppc_opt OPT=-O2 TRACE=0 EXTRA="-DWII_PS_FAST_MADD -DWII_FLAT_RAM" B=$B ./build_launcher.sh > build/test_w14_build.txt 2>&1 || { tail -5 build/test_w14_build.txt; echo "FAIL: build"; exit 1; }
D=$(mktemp -d); trap 'rm -rf "$D"' EXIT
python3 tools/disc_swap.py private_disc "$D/disc" Stage/01-01.arc Stage/01-04.arc > /dev/null || { echo "FAIL: disc_swap"; exit 1; }
run() { n=$1; cp -r private_saves "$D/saves_$n"
  timeout 250 $B/wii_launcher main.dol --disc "$D/disc" --rels private_rels --nand private_nand --saves "$D/saves_$n" --timeout 220 --gx-null --gx-thread --ax-thread --wg-fast --gx-dd-idle --turbo \
    --press "A@300-20000/90" --press-at worldSelectMapGuide "DOWN@790:10,2@990-20000/120" --press-at preGame "$2" --stop-at-retrace 7000 --prof-rip "$D/rip_$n" --prof-rip-instr 100003 --prof-rip-from 2500 > build/test_w14_$n.txt 2>&1
  echo $? > build/test_w14_$n.rc; }
run a "2@200-20000/8:4,DOWN@200-20000/50:44" & run b "2@200-20000/16:4,DOWN@200-20000/100:50" & wait
fail=0
for n in a b; do
  rc=$(cat build/test_w14_$n.rc); w=$(python3 tools/prof_rip.py $B/wii_launcher "$D/rip_$n" --top 4000 | awk '/800ECAE0/ && !f { print $3; f = 1 }')
  if [ "$rc" != 2 ]; then echo "FAIL: script $n: exit $rc (expected 2, --stop-at-retrace): $(grep '==== stop' build/test_w14_$n.txt | head -1 | cut -c1-150)"; fail=1
  elif [ "${w:-0}" -lt 20 ]; then echo "FAIL: script $n: the wave function was seen ${w:-0} times"; fail=1
  else echo "ok: script $n: 7000 retraces, the wave function in $w samples"; fi
done
[ $fail = 0 ] && echo "level 1-4 under water: passed" || exit 1
