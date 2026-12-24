#!/bin/sh
# wii_axfx.c vs the game's own recompiled code. Skips without ppc/ and main.dol (both private to wauwau).
cd "$(dirname "$0")" || exit 1
[ -f ppc/ppc_recomp.111.cpp ] && [ -f main.dol ] || { echo "SKIPPED: no ppc/ or main.dol"; exit 0; }
B=build/axfx; mkdir -p $B; X=${XENON:-$HOME/XenonRecomp}
inc="-I ppc -I . -I $X/XenonUtils -I $X/thirdparty/simde"
F=$(grep -lE 'PPC_FUNC_IMPL\(__imp__sub_(801A5C10|801A2B10|801A25C0|801A2450|801A00C0|801AC440|80004364|802DCD58|801A0260)\)' ppc/ppc_recomp.*.cpp)
for f in $F; do
  o=$B/$(basename $f .cpp).o
  [ $o -nt $f ] || echo "$f $o"
done | xargs -r -n2 -P8 sh -c "clang++ -std=c++20 -O1 -w $inc -c \$0 -o \$1" || exit 1
clang -std=c11 -O2 -Wall -Wextra -Werror -I. -c wii_axfx.c -o $B/axfx.o && clang -std=c11 -O2 -I. -c wii_mem.c -o $B/mem.o &&
clang++ -std=c++20 -O1 -Wall $inc -no-pie test_wii_axfx.cpp $B/axfx.o $B/mem.o $(for f in $F; do echo $B/$(basename $f .cpp).o; done) -Wl,--unresolved-symbols=ignore-all -o $B/t_axfx || exit 1
$B/t_axfx main.dol ${1:-300}
