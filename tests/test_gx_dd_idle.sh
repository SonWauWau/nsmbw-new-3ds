#!/bin/sh
# --gx-dd-idle (default on the 3DS): GXDrawDone sleeps in the game's idle loop until the GX thread is done, interrupts are
# delivered meanwhile. Real game, title + map, optimized code. Both ways must reach the same retrace in turbo (no deadlock) and
# draw about as many frames, the idle way must really have waited there, and in real time it must not lose a retrace per frame.
# Skipped without his game files / ppc_opt. B=DIR: another build of the launcher (it is not rebuilt then).
cd "$(dirname "$0")" || exit 1
for d in main.dol private_disc private_rels private_nand private_saves ppc_opt; do [ -e $d ] || { echo "SKIP: no $d"; exit 0; }; done
if [ -z "$B" ]; then
  B=build/launcher_prof2
  PPC=ppc_opt OPT=-O2 TRACE=0 EXTRA="-DWII_PS_FAST_MADD -DWII_FLAT_RAM" B=$B ./build_launcher.sh > build/test_gx_dd_build.txt 2>&1 || { tail -5 build/test_gx_dd_build.txt; echo "FAIL: build"; exit 1; }
fi
run() { n=$1; shift; rm -rf build/saves_tdd_$n; cp -r private_saves build/saves_tdd_$n
  timeout 70 $B/wii_launcher main.dol --disc private_disc --rels private_rels --nand private_nand --saves build/saves_tdd_$n --timeout 60 \
    --gx-null --gx-thread --ax-thread --wg-fast --press "A@300-1250/90" "$@" > build/tdd_$n.txt 2>&1
  echo $? > build/tdd_$n.rc; rm -rf build/saves_tdd_$n; }
run idle --gx-dd-idle --turbo --stop-at-retrace 3000 & run block --gx-dd-block --turbo --stop-at-retrace 3000 &
run real --gx-dd-idle --stop-at-retrace 900 & run realb --gx-dd-block --stop-at-retrace 900 &
# the GX thread needs 9 ms twice a frame: retraces fall into the waits; each may cost at most its own frame
run late --gx-dd-idle --gx-dd-late 9 --stop-at-retrace 900 & wait
fail=0
for n in idle block real realb late; do
  rc=$(cat build/tdd_$n.rc); [ "$rc" = 2 ] || { echo "FAIL: run $n: exit $rc (expected 2, --stop-at-retrace)"; tail -3 build/tdd_$n.txt | cut -c1-200; fail=1; }
  s=$(sed -n 's/^GX thread: .* game waited in GXDrawDone \([0-9]*\) of \([0-9]*\) times.*/\1 \2/p' build/tdd_$n.txt | tail -1); s=${s:-0 0}
  eval "w_$n=${s% *} d_$n=${s#* }"; echo "$n: ${s#* } GXDrawDones, ${s% *} waits"
done
[ $w_idle -gt 1000 ] && [ $w_real -gt 200 ] || { echo "FAIL: the idle way hardly ran"; fail=1; }
near() { [ $(($2 * 100)) -gt $(($3 * 95)) ] && [ $(($2 * 95)) -lt $(($3 * 100)) ] || { echo "FAIL: $1: number of frames differs by more than 5 %"; fail=1; }; }
[ $((d_late * 100)) -gt $((d_realb * 85)) ] || { echo "FAIL: a slow GX thread: only $d_late GXDrawDones (retraces lost in the wait)"; fail=1; }
near turbo $d_idle $d_block; near "real time" $d_real $d_realb
[ $fail -eq 0 ] && echo "GXDrawDone in the idle loop: passed"; exit $fail
