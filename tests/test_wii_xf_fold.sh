#!/bin/sh
# wii_xf_fold.c against the real vertex shader (assembled with picasso, run by the host model wii_pica_vsh.c).
# Skipped (not failed) without devkitPro's picasso.
cd "$(dirname "$0")" || exit 1
. ./devkit_env.sh >/dev/null 2>&1
P="$DEVKITPRO/tools/bin/picasso"
[ -x "$P" ] || { echo "SKIPPED: picasso not installed (devkitPro)"; exit 0; }
T=$(mktemp -d)
"$P" -o $T/gx_xf.shbin 3ds/launcher/source/gx_xf.v.pica || { echo "FAIL: picasso gx_xf"; rm -rf $T; exit 1; }
gcc -std=gnu11 -O2 -Wall -Wextra -I. test_wii_xf_fold.c wii_xf_fold.c wii_xf_layout.c wii_gx.c wii_pica_vsh.c -lm -o $T/t && $T/t $T/gx_xf.shbin; r=$?
rm -rf $T
exit $r
