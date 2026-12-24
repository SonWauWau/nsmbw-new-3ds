#!/bin/sh
# Real game, title + world map + 1-1, optimized code, no real clock (wii_dvdthread.h):
#  - disc reads on their own thread vs. done in the idle loop: same guest RAM and same sound, byte for byte;
#  - against the old way (the game stands still, callback at once) scenes shift by a few retraces, so RAM cannot be compared: the same
#    files must be read with the same lengths in the same number (without the music streams, which refill by time).
#    The end (4700) lies between the entry of 1-1 (about 3930) and the next one after Mario has died (4850 / 4920): not in the middle of loading.
# Skipped without his game files / ppc_opt.
cd "$(dirname "$0")" || exit 1
for d in main.dol private_disc private_rels private_nand private_saves ppc_opt; do [ -e $d ] || { echo "SKIP: no $d"; exit 0; }; done
B=build/launcher_prof2
PPC=ppc_opt OPT=-O2 TRACE=0 EXTRA="-DWII_PS_FAST_MADD -DWII_FLAT_RAM" B=$B ./build_launcher.sh > build/test_dvd_thread_build.txt 2>&1 || { tail -5 build/test_dvd_thread_build.txt; echo "FAIL: build"; exit 1; }
run() { n=$1; shift; rm -rf build/saves_tdv_$n; cp -r private_saves build/saves_tdv_$n
  timeout 200 $B/wii_launcher main.dol --disc private_disc --rels private_rels --nand private_nand --saves build/saves_tdv_$n --timeout 180 \
    --lockstep build/tdv_$n.bin --lockstep-every 50 --wav build/tdv_$n.wav \
    --press "A@300-1250/90,DOWN@1700:10,2@1900-2300/120,DOWN@2420:30,2@2560-2800/80,DOWN@2960-15900/200:180,2@2990-15900/90:25" --stop-at-retrace 4700 --gx-null --gx-thread --wg-fast "$@" > build/tdv_$n.txt 2>&1
  echo $? > build/tdv_$n.rc; rm -rf build/saves_tdv_$n; }
run sync --dvd-sync & run late --dvd-late & run thread --dvd-thread --ax-thread & wait
fail=0
ok() { echo "ok: $1"; }; bad() { echo "FAIL: $1"; fail=1; }
for n in sync late thread; do [ "$(cat build/tdv_$n.rc)" = 2 ] || bad "run $n: exit $(cat build/tdv_$n.rc) (expected 2, --stop-at-retrace), build/tdv_$n.txt"
  grep 'dvd read' build/tdv_$n.txt | grep -v '\.brstm' | awk '{print $3,$7}' | sort > build/tdv_$n.files; done
r=$(python3 tools/lockstep_cmp.py build/tdv_late.bin build/tdv_thread.bin | tail -1)
case "$r" in *" 0 differ") ok "disc thread: RAM $r" ;; *) bad "disc thread: $r" ;; esac
[ "$(stat -c %s build/tdv_late.wav)" -gt 1000000 ] && cmp -s build/tdv_late.wav build/tdv_thread.wav && ok "disc thread: sound identical" || bad "disc thread: the sound differs"
c=$(sed -n 's/^disc thread: \([0-9]*\) reads.*/\1/p' build/tdv_thread.txt)
[ "${c:-0}" -gt 500 ] && ok "$c reads on the disc thread" || bad "reads on the disc thread: '$c'"
k=$(wc -l < build/tdv_sync.files)
for n in late thread; do [ "$k" -gt 300 ] && cmp -s build/tdv_sync.files build/tdv_$n.files && ok "$n: the same $k file reads as without it" || bad "$n: other files read than without it (diff build/tdv_sync.files build/tdv_$n.files)"; done
rm -f build/tdv_*.wav build/tdv_*.bin
[ $fail = 0 ] && echo "disc thread in the real game: passed" || exit 1
