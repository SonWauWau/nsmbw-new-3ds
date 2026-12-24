#!/bin/sh
# wii_collide.h vs the game's own recompiled code. Skips without ppc/ and main.dol (both private to wauwau).
cd "$(dirname "$0")" || exit 1
[ -f ppc/ppc_recomp.42.cpp ] && [ -f main.dol ] || { echo "SKIPPED: no ppc/ or main.dol"; exit 0; }
B=build/collide; mkdir -p $B; X=${XENON:-$HOME/XenonRecomp}
inc="-I ppc -I . -I $X/XenonUtils -I $X/thirdparty/simde"
F=$(grep -lE 'PPC_FUNC_IMPL\(__imp__sub_(8008C9E0|8008C6E0|8008CBA0|8008CF80|8008D460|8008D8B0|8008CDA0|8008C510|8008D450|802DCD54|802DCDA0|802BE640|801611C0|80237BD0|80237C40|802BE470)\)' ppc/ppc_recomp.*.cpp)
for f in $F; do o=$B/$(basename $f .cpp).o; [ $o -nt $f ] || echo "$f $o"; done | xargs -r -n2 -P8 sh -c "clang++ -std=c++20 -O1 -w $inc -c \$0 -o \$1" || exit 1
clang -std=c11 -O2 -I. -c wii_mem.c -o $B/mem.o &&
clang++ -std=c++20 -O1 -Wall $inc -no-pie test_wii_collide.cpp $B/mem.o $(for f in $F; do echo $B/$(basename $f .cpp).o; done) -Wl,--unresolved-symbols=ignore-all -o $B/t_collide || exit 1
$B/t_collide main.dol ${1:-3000}
