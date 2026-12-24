#!/bin/sh
# Real game, title + world map + 1-1 (Mario walking), optimized code, no real clock:
#  - sound mixed at once / as late as allowed / on its own thread (wii_axthread.h): same guest RAM and same sound, byte for byte;
#  - GX pipe stores straight into the GX thread's ring vs. through the gather buffer (wii_gxfifo.h): same command stream (hash),
#    same RAM except the FIFO itself (0x806E0160-0x8076015C: only the GPU would read it; direct mode does not write it).
# Skipped without his game files / ppc_opt.
cd "$(dirname "$0")" || exit 1
for d in main.dol private_disc private_rels private_nand private_saves ppc_opt; do [ -e $d ] || { echo "SKIP: no $d"; exit 0; }; done
B=build/launcher_prof2
PPC=ppc_opt OPT=-O2 TRACE=0 EXTRA="-DWII_PS_FAST_MADD -DWII_FLAT_RAM" B=$B ./build_launcher.sh > build/test_ax_thread_build.txt 2>&1 || { tail -5 build/test_ax_thread_build.txt; echo "FAIL: build"; exit 1; }
run() { n=$1; shift; rm -rf build/saves_tax_$n; cp -r private_saves build/saves_tax_$n
  timeout 200 $B/wii_launcher main.dol --disc private_disc --rels private_rels --nand private_nand --saves build/saves_tax_$n --timeout 180 \
    --lockstep build/tax_$n.bin --lockstep-every 50 --wav build/tax_$n.wav --gx-stream-hash \
    --press "A@300-1250/90,DOWN@1700:10,2@1900-2300/120,DOWN@2420:30,2@2560-2800/80,DOWN@2960-15900/200:180,2@2990-15900/90:25" --stop-at-retrace 5000 --gx-null --gx-thread --wg-fast "$@" > build/tax_$n.txt 2>&1
  echo $? > build/tax_$n.rc; rm -rf build/saves_tax_$n; }
run sync --ax-sync & run late --ax-late & run thread --ax-thread & run gather --ax-sync --wg-gather --gx-state-check & wait
fail=0
ok() { echo "ok: $1"; }; bad() { echo "FAIL: $1"; fail=1; }
for n in sync late thread gather; do [ "$(cat build/tax_$n.rc)" = 2 ] || bad "run $n: exit $(cat build/tax_$n.rc) (expected 2, --stop-at-retrace), build/tax_$n.txt"; done
for n in late thread; do
  grep -q 'sound mixing: ' build/tax_$n.txt || bad "$n: mode not on"
  r=$(python3 tools/lockstep_cmp.py build/tax_sync.bin build/tax_$n.bin | tail -1)
  case "$r" in *" 0 differ") ok "sound $n: RAM $r" ;; *) bad "sound $n: $r" ;; esac
  [ "$(stat -c %s build/tax_sync.wav)" -gt 1000000 ] && cmp -s build/tax_sync.wav build/tax_$n.wav && ok "sound $n: $(stat -c %s build/tax_$n.wav) bytes of sound identical" || bad "sound $n: the sound differs"
done
h=$(grep -c 'GX stream hash' build/tax_sync.txt)
grep 'GX stream hash' build/tax_sync.txt > build/tax_h1; grep 'GX stream hash' build/tax_gather.txt > build/tax_h2
[ "$h" -ge 15 ] && cmp -s build/tax_h1 build/tax_h2 && ok "GX stream identical ($h blocks of 16 MB)" || bad "GX stream differs ($h blocks)"
python3 - <<'P' && ok "RAM identical outside the GX FIFO" || bad "RAM differs outside the GX FIFO"
import struct, sys
M1, M2 = 0x01E00000 // 4096, 0x03400000 // 4096; REC = 4 * (2 + M1 + M2)
a, b = open('build/tax_sync.bin', 'rb').read(), open('build/tax_gather.bin', 'rb').read(); s = set()
for k in range(min(len(a), len(b)) // REC):
    p, q = struct.unpack_from(f'<{REC // 4}I', a, k * REC), struct.unpack_from(f'<{REC // 4}I', b, k * REC)
    s |= {0x80000000 + i * 4096 if i < M1 else 0x90000000 + (i - M1) * 4096 for i in range(M1 + M2) if p[2 + i] != q[2 + i]}
sys.exit(not (len(a) == len(b) and len(a) > 50 * REC and s and min(s) >= 0x806E0000 and max(s) <= 0x80760000))
P
c=$(sed -n 's/.*; \([0-9]*\) compared with a fresh one, \([0-9]*\) of them out of date.*/\1 \2/p' build/tax_gather.txt)
[ "${c% *}" -gt 500000 ] && [ "${c#* }" = 0 ] && ok "GX state: ${c% *} draws compared with a fresh state, 0 out of date" || bad "GX state check: '$c'"
rm -f build/tax_*.wav build/tax_*.bin
[ $fail = 0 ] && echo "sound thread / direct GX ring in the real game: passed" || exit 1
