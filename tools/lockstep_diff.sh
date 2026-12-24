#!/bin/bash
# RAM of two launcher builds at guest retrace R (--lockstep clock), differing words: tools/lockstep_diff.sh R [binA binB]
cd "$(dirname "$0")/.."; R=$1; A=${2:-build/ls_ref/wii_launcher}; B=${3:-build/ls_opt/wii_launcher}
PRESS=${PRESS:-"A@300-1250/90,DOWN@1700:10,2@1900-40000/120"}
one(){ rm -rf build/saves_d$1 build/ramd_$1; mkdir -p build/ramd_$1; cp -r private_saves build/saves_d$1; $2 main.dol --disc private_disc --rels private_rels --nand private_nand --saves build/saves_d$1 --lockstep /dev/null --timeout 900 --press "$PRESS" --stop-at-retrace $R --dump-ram build/ramd_$1/r > build/ramd_$1/log.txt 2>&1; }
one a $A & one b $B & wait; ls build/ramd_a | head -5
