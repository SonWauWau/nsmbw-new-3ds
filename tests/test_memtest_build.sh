#!/bin/sh
# Builds 3ds/memtest and checks the binary measures for real:
#  1. largest_left() still calls malloc (v1: GCC -O2 removed malloc/free and "measured" 511.9 MB),
#  2. .bss holds the 38.9 MB code stand-in, 3. the 12 MB linear heap request is linked in,
#  4. memtest.cia (makerom) asks for the New 3DS 178 MB mode (exheader byte, tools/cia_sysmode.py).
# Skips (exit 0) when devkitARM is not installed.
cd "$(dirname "$0")" || exit 1
. ./devkit_env.sh >/dev/null 2>&1
[ -x "$DEVKITARM/bin/arm-none-eabi-gcc" ] || { echo "SKIPPED: devkitARM not installed"; exit 0; }
P=$DEVKITARM/bin/arm-none-eabi-
make -s -C 3ds/memtest >/dev/null || { echo "FAIL: memtest build"; exit 1; }
E=3ds/memtest/memtest.elf
fail=0
calls=$(${P}objdump -d $E | awk '/<largest_left>:/,/^$/' | grep -cE '\b(blx|bl)\b')
[ "$calls" -ge 1 ] && echo "ok: largest_left calls malloc ($calls calls)" || { echo "FAIL: largest_left has no call (malloc elided)"; fail=1; }
bss=$(${P}size $E | awk 'NR==2{print $3}')
[ "$bss" -ge 40789606 ] && echo "ok: bss $bss >= 38.9 MB" || { echo "FAIL: bss $bss < 38.9 MB"; fail=1; }
lin=$(${P}nm $E | awk '$3=="__ctru_linear_heap_size"{print $2}')
[ "$lin" = "D" ] && echo "ok: __ctru_linear_heap_size overridden (strong .data symbol)" || { echo "FAIL: linear heap size not overridden (nm type '$lin')"; fail=1; }
if [ -x "$MAKEROM" ]; then
  m=$(sh 3ds/memtest/build_cia.sh 2>&1 | tail -1)
  echo "$m" | grep -q "New 3DS mode 2 = 178MB" && echo "ok: CIA $m" || { echo "FAIL: CIA mode: $m"; fail=1; }
  n=4
else
  echo "SKIPPED: CIA (makerom not installed)"; n=3
fi
[ $fail = 0 ] && echo "memtest build: $n passed" || exit 1
