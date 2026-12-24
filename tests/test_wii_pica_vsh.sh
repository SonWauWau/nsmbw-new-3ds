#!/bin/sh
# Host PICA vertex shader model (wii_pica_vsh.c) on small shaders (tests_pica/*.v.pica) assembled with picasso:
# results against hand-computed values (test_wii_pica_vsh.c). Skipped (not failed) without devkitPro's picasso.
cd "$(dirname "$0")" || exit 1
. ./devkit_env.sh >/dev/null 2>&1
P="$DEVKITPRO/tools/bin/picasso"
[ -x "$P" ] || { echo "SKIPPED: picasso not installed (devkitPro)"; exit 0; }
T=$(mktemp -d)
"$P" -o $T/gx_xf.shbin 3ds/launcher/source/gx_xf.v.pica || { echo "FAIL: picasso gx_xf"; exit 1; }
for f in arith special flow bad_twice bad_never bad_mova; do "$P" -o $T/$f.shbin tests_pica/$f.v.pica || { echo "FAIL: picasso $f"; exit 1; }; done
gcc -std=c11 -O2 -Wall -Wextra wii_pica_vsh.c test_wii_pica_vsh.c -lm -o $T/t || exit 1
$T/t $T; r=$?
rm -rf $T
exit $r
