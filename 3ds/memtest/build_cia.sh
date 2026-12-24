#!/bin/sh
# Builds memtest.cia (New 3DS 178 MB mode, see memtest.rsf) from memtest.elf. Needs devkitARM + makerom.
cd "$(dirname "$0")" || exit 1
. ../../devkit_env.sh
make -s >/dev/null || exit 1
"$MAKEROM" -f cia -o memtest.cia -elf memtest.elf -rsf memtest.rsf -icon memtest.smdh -exefslogo -target t || exit 1
python3 ../../tools/cia_sysmode.py memtest.cia
