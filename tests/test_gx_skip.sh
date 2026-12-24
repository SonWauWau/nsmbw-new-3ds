#!/bin/bash
# What wii_gx_opt_skip leaves out (runs, copies, clears) must not change a pixel: random streams (test_gx_skip_make.c) through the real
# vertex shader (picasso + wii_pica_vsh.c) and the software PICA, every frame compared:
#   a: everything drawn (--no-skip)   b: skipping   c: skipping, half of the frames left out (streams whose frames stand alone)
# usage: test_gx_skip.sh [SEEDS 48] [FRAMES 60] [FIRST 1]     R=another gx_replay   STOP=1: end at the first difference (tools/mutate_cia40.sh)
cd "$(dirname "$0")" || exit 1
. ./devkit_env.sh >/dev/null 2>&1
P="$DEVKITPRO/tools/bin/picasso"
[ -x "$P" ] || { echo "SKIPPED: picasso not installed (devkitPro)"; exit 0; }
N=${1:-48}; export F=${2:-60}; FIRST=${3:-1}
[ -n "$R" ] || { sh tools/build_gx_replay.sh || exit 1; }
export R=${R:-$PWD/build/gx_replay} T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
"$P" -o "$T/gx_xf.shbin" 3ds/launcher/source/gx_xf.v.pica || { echo "FAIL: picasso gx_xf"; exit 1; }
gcc -std=gnu11 -O2 -Wall -Wextra test_gx_skip_make.c -o "$T/make" || exit 1
one() {
    s=$1; D="$T/$s"; own=; [ $((s % 2)) = 0 ] && own=own
    mkdir -p "$D/a" "$D/b" "$D/c"; "$T/make" "$s" "$F" "$D/d" "$D/r" $own || { echo "$s FAIL make"; return; }
    x="--xf $T/gx_xf.shbin"; [ $((s % 8)) = 7 ] && x=                         # some with the vertices transformed on the CPU,
    [ $((s % 4)) = 1 ] && x="$x --no-fold"                                    # some through the shader's general path (the matrix rows as they were sent)
    "$R" "$D/d" "$D/r" /dev/null --frames "$D/a" --no-skip $x > "$D/a.txt" 2>&1 || echo "$s FAIL a"
    "$R" "$D/d" "$D/r" /dev/null --frames "$D/b" --vcache 1 --efb-row $((s % 3 ? 640 : 1024)) $x > "$D/b.txt" 2>&1 || echo "$s FAIL b"
    bad=0; for f in "$D"/a/*.ppm; do cmp -s "$f" "$D/b/${f##*/}" || { bad=$((bad+1)); w=${f##*/}; }; done
    n=$(ls "$D/a" | wc -l); [ "$n" = "$F" ] || echo "$s FAIL: $n frames"
    [ $bad = 0 ] || echo "$s FAIL: $bad of $n frames look different with skipping ($w)"
    c=0
    if [ -n "$own" ]; then
        "$R" "$D/d" "$D/r" /dev/null --frames "$D/c" --leave-out "$((s / 2))" $x > "$D/c.txt" 2>&1 || echo "$s FAIL c"
        bad=0; for f in "$D"/c/*.ppm; do c=$((c+1)); cmp -s "$f" "$D/a/${f##*/}" || { bad=$((bad+1)); w=${f##*/}; }; done
        [ $bad = 0 ] || echo "$s FAIL: $bad of $c frames look different after left-out ones ($w)"
        [ "$c" -gt $((F / 4)) ] && [ "$c" -lt $((F * 9 / 10)) ] || echo "$s FAIL: $c of $F frames drawn with --leave-out"
    fi
    [ -n "$own" ] && echo "anew $(grep -o 'made anew [0-9]*' "$D/c.txt" | cut -d' ' -f3)"
    echo "frames $n $c $(grep 'not drawn because' "$D/b.txt" | tr -c '0-9\n' ' ')"
    [ -n "$KEEP" ] && cp -r "$D" "$KEEP/" ; rm -rf "$D"
}
export -f one
seq "$FIRST" $((FIRST + N - 1)) | xargs -P 6 -I{} bash -c 'o=$(one {}); echo "$o"; case "$STOP$o" in 1*FAIL*) exit 255 ;; esac' > "$T/out" 2>"$T/err"
[ "$STOP" = 1 ] && grep -q FAIL "$T/out" && exit 1
grep FAIL "$T/out" | sort -n | head -12
awk '/^anew/ { an += $2 } /^frames/ { a += $2; c += $3; for (i = 4; i <= NF; i++) s[i] += $i; k = NF }
     END { printf "skipping: %d frames as without it, %d as without leaving frames out; left out: %d runs, %d copies of one colour, %d copies as before, %d clears; %d copies of a part, %d runs cut; %d of %d runs beside the picture drawn\n",
                  a, c, s[4], s[5], s[6], s[7], s[8], s[9], s[11], s[10];
           printf "the EFB cleared between two drawn frames (another number of pixels): %d times\n", an; if (an < 20) { print "FAIL: never cleared between two frames"; exit 1 }
           for (i = 4; i <= 10; i++) if (s[i] < 20) { print "FAIL: the streams do not make every case (" i - 3 ")"; exit 1 } }' "$T/out" || exit 1
! grep -q FAIL "$T/out"
