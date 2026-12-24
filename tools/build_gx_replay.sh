#!/bin/sh
# Builds tools/gx_replay (host): wii_gx.c + wii_gx_soft.c + wii_pica_vsh.c + wii_gxthread.c (--thread) + wii_xf_layout.c (--xf-layout) + wii_xf_fold.c. Output build/gx_replay.
cd "$(dirname "$0")/.." || exit 1
mkdir -p build
# Tests that run side by side all call this: one builds, the others wait and find it done; a running gx_replay keeps its old file (mv).
exec 9>build/.gx_replay.lock; flock 9
[ -x build/gx_replay ] && [ -z "$(find tools/gx_replay.c tools/*.h tools/build_gx_replay.sh wii_*.c wii_*.h 3ds/launcher/source/*.h -newer build/gx_replay)" ] && exit 0
cc -std=gnu11 -O2 -g -Wall -Wextra -Wno-unused-parameter -I. -o build/gx_replay.new tools/gx_replay.c wii_gx.c wii_gx_soft.c wii_pica_vsh.c wii_gxthread.c wii_xf_layout.c wii_xf_fold.c -lm -pthread && mv -f build/gx_replay.new build/gx_replay
