#!/bin/bash
# branch_hints.sh [LEVEL ..]: plays the levels (default: every one of the disc, and the map) on the PC, each in 1-1's place, counts which way every
# branch of the game's code goes (tools/branch_hints.py) and writes 3ds/launcher/branch_hints.txt. Then: python3 tools/ppc_opt.py
# Needed again only when ppc/ changes. About 12 minutes on 16 cores.
cd "$(dirname "$0")/.." || exit 1
T=build/branch_hints.d; mkdir -p $T; O=build/launcher_cnt
python3 tools/branch_hints.py count ppc_opt $T/src || exit 1
rm -rf $O; PPC=$T/src OPT=-O1 TRACE=0 EXTRA="-DWII_PS_FAST_MADD -DWII_FLAT_RAM -include $T/src/branch_count.h" B=$O ./build_launcher.sh > $T/build.log 2>&1 || { tail -5 $T/build.log; exit 1; }
one() {
    local l=$1 D=$T/disc_$1 P="DOWN@790:10,2@990-20000/120" N=6500; [ $l = map ] && { D=private_disc; P="DOWN@790-20000/300:60,UP@940-20000/300:60"; N=3000; }
    [ $l = map ] || { rm -rf $D; python3 tools/disc_swap.py private_disc $D Stage/01-01.arc Stage/$l.arc > /dev/null || exit 1; }
    rm -rf $T/saves_$l; cp -r private_saves $T/saves_$l
    WII_BRANCHES=$T/$l.bin timeout 500 $O/wii_launcher main.dol --disc $D --rels private_rels --nand private_nand --saves $T/saves_$l --timeout 490 --gx-null --gx-thread --ax-thread --wg-fast --gx-dd-idle --turbo --gx-tex-mb 24 \
        --press "A@300-20000/90" --press-at worldSelectMapGuide "$P" --press-at preGame "DOWN@240-20000/200:180,2@270-20000/90:25" --stop-at-retrace $N > $T/$l.log 2>&1
    # 02-24 never gets there: sub_80101AA0 (wraps an x position in a room without ends) goes round for ever in its first room. The game leaves
    # that loop only when it plays world 2, level 24, area 0 (bytes 1, 23, 0 at the level's info + 4620), and here it believes it is in 1-1.
    [ $? = 2 ] && ! grep -q 'stop: timeout' $T/$l.log || { echo "$l: did not run to its end, not counted"; rm -f $T/$l.bin; }
    rm -rf $T/saves_$l; [ $l = map ] || rm -rf $D
}
export -f one; export T O; rm -f $T/*.bin
{ if [ $# -gt 0 ]; then printf '%s\n' "$@"; else (cd private_disc/files/Stage; ls | sed -n 's/^\([0-9][0-9]-[0-9][0-9]\)\.arc$/\1/p'); echo map; fi; } | xargs -P 10 -I{} bash -c 'one {}'
python3 tools/branch_hints.py sum $T/src/branch_ids.txt 3ds/launcher/branch_hints.txt $T/*.bin
