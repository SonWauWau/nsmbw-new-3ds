#!/bin/sh
# dis.sh ADDR : print recompiled function sub_ADDR as its PPC disassembly comments, with labels
cd /home/user/wii_recomp
A=$(echo $1 | tr a-f A-F)
f=$(grep -l "PPC_FUNC_IMPL(__imp__sub_$A)" ppc/*.cpp | head -1)
[ -z "$f" ] && { echo "no sub_$A"; exit 1; }
awk -v A="$A" 'index($0, "PPC_FUNC_IMPL(__imp__sub_" A ")"){on=1} on && /^loc_/ {print} on && /^\t\/\/ / {sub(/^\t\/\/ /,"    "); print} on && /^}/ {exit}' $f
