#!/bin/bash
# func_order.sh [ELF]: records which functions the game calls in what order (four levels, the map) and writes 3ds/launcher/func_order.txt,
# the order build_3ds.sh links them in. Needs build/launcher_ord (tools/call_order.h says how to build it) and the ELF of a 3DS build with ppc_opt.
# Only addresses are recorded, but they come from wauwau's game files: private like ppc/.
cd "$(dirname "$0")/.." || exit 1
. ./devkit_env.sh; ELF=${1:-build/3ds/nsmbw.elf}; T=build/func_order.d; mkdir -p $T
[ -x build/launcher_ord/wii_launcher ] || { echo "build/launcher_ord is missing: see tools/call_order.h"; exit 1; }
gcc -std=gnu11 -O2 -Wall -Wextra tools/func_order.c -o $T/func_order || exit 1
rec() {      # name, stage in 1-1's place, first retrace, frames, step
    local D=private_disc; [ "$2" = - ] || { D=$T/disc_$1; rm -rf "$D"; python3 tools/disc_swap.py private_disc "$D" Stage/01-01.arc "Stage/$2.arc" > /dev/null || exit 1; }
    rm -rf "$T/saves_$1"; cp -r private_saves "$T/saves_$1"
    WII_ORDER="$T/$1.bin $3 $4 $5" timeout 580 build/launcher_ord/wii_launcher main.dol --disc "$D" --rels private_rels --nand private_nand --saves "$T/saves_$1" --timeout 570 \
        --gx-null --gx-thread --ax-thread --wg-fast --gx-dd-idle --turbo --press "A@300-20000/90" --press-at worldSelectMapGuide "DOWN@790:10,2@990-20000/120" \
        --press-at preGame "DOWN@240-20000/200:180,2@270-20000/90:25" --stop-at-retrace $(($3 + $4 * $5 + 5)) > "$T/$1.log" 2>&1
    rm -rf "$T/saves_$1"; [ -s "$T/$1.bin" ] || { echo "no trace: $1"; exit 1; }
}
rec 11 - 3600 60 37 & rec 12 01-02 2650 60 37 & rec 14 01-04 3700 60 37 & rec 1t 01-22 3600 60 37 & rec map - 1100 20 13 & wait
arm-none-eabi-nm -S "$ELF" | awk '$4 ~ /^(__imp__|fast_)sub_[0-9A-F]{8}$/ && $2 != "" {n = $4; f = n ~ /^fast_/; sub(/^.*sub_/, "", n); if (f || !(n in s)) s[n] = $2 " " $1} END {for (n in s) print n, s[n]}' | sort > $T/sizes.txt   # fast_sub_X (wii_ctxreg.h): the function; __imp__sub_X is then only the way in for pointers
$T/func_order $T/sizes.txt $T/order.txt $T/11.bin $T/12.bin $T/14.bin $T/1t.bin $T/map.bin || exit 1
{ echo "# Order of the recompiled functions in the 3DS program (guest addresses), written by tools/func_order.c from call traces of 1-1, 1-2, 1-4, the tower and the map (tools/func_order.sh)."; cat $T/order.txt; } > 3ds/launcher/func_order.txt
