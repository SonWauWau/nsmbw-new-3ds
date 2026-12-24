#!/bin/bash
# Faults put into copies of the CIA 43 changes (textures decoded fast, safety checks in pieces, pictures by the screen's refresh, frame log);
# each must be caught by its test.   tools/mutate_cia43.sh   (~20 s)
cd "$(dirname "$0")/.." || exit 1
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT; J=${JOBS:-8}
mkdir -p $W/base; cp wii_*.h wii_gx.c test_wii_gx_texfast.c test_wii_gx_steps.c test_wii_gx_cache.c test_gx_show.c test_frame_log.c test_wii_cx.c 3ds/launcher/source/gx_show.h 3ds/launcher/source/frame_log.h $W/base/
run() { case $1 in
  tex) gcc -std=gnu11 -O2 -w -I. test_wii_gx_texfast.c wii_gx.c -lm -o t 2>err || return 9 ;;
  steps) gcc -std=gnu11 -O2 -w -I. wii_gx.c test_wii_gx_steps.c -lm -o t 2>err || return 9 ;;
  show) gcc -std=c11 -O2 -w -I. test_gx_show.c -lm -o t 2>err || return 9 ;;
  log) gcc -std=c11 -O2 -w -I. test_frame_log.c -lm -o t 2>err || return 9 ;;
  cx) gcc -std=c11 -O2 -w -I. test_wii_cx.c -o t 2>err || return 9 ;;
esac; timeout 100 ./t; }
n=0
one() { # suite file sed-expression what
  D=$W/m$n; cp -r $W/base $D; cd $D || exit 1
  if [ -n "$2" ]; then cp $2 save; sed -i "$3" $2; if cmp -s save $2; then echo "FAIL: mutant did not change anything: $4" >$W/r$n; return; fi; fi
  run $1 >out 2>&1; r=$?
  if [ $r = 9 ]; then echo "FAIL: does not compile: $4 $(head -c 200 err)" >$W/r$n
  elif [ -z "$2" ]; then [ $r = 0 ] && echo "ok: $1 passes without a fault" >$W/r$n || echo "FAIL: $1 does not pass without a fault: $(tail -1 out)" >$W/r$n
  elif [ $r != 0 ]; then echo "caught: $4" >$W/r$n; else echo "MISSED: $4" >$W/r$n; fi
}
mutant() { n=$((n + 1)); (one "$@") 2>/dev/null & [ $((n % J)) = 0 ] && wait; }
for s in tex steps show log cx; do mutant $s "" "" ""; done
X=wii_gx_texfast.h; G=wii_gx.c; S=gx_show.h; F=frame_log.h
mutant tex $X 's/43691u >> 17/21845u >> 16/' 'a third, rounded wrong'
mutant tex $X 's/if (c0 > c1) {/if (c0 >= c1) {/' 'CMPR: equal colours take the four-colour way'
mutant tex $X 's/n - i > 256 ? i + 256/n - i > 512 ? i + 512/' 'the sums overflow'
mutant tex $X 's/if (w == was) continue;/if ((w \& 0xFFFFFF) == (was \& 0xFFFFFF)) continue;/' 'a texel that differs in its alpha only is passed over'
mutant tex $X 's/if (w \& 1) {/if (0) {/' 'smaller level: the last column of an odd width is lost'
mutant tex $X 's/n6 \& 0x0300u/n6 \& 0x0100u/' 'RGB565 picked for a green it cannot hold'
mutant steps $G 's/#define TEX_STEP_QUIET 16384u/#define TEX_STEP_QUIET 1048576u/' 'everything checked in one frame again'
mutant steps $G 's/#define TEX_STEP_SAMPLED 32768u/#define TEX_STEP_SAMPLED 1048576u/' 'the same without reports'
mutant steps $G 's/    if (((uint64_t)h1 << 32 | h2) != e->hash) return 0;/    ;/' 'a finished check says nothing'
mutant steps $G 's/    if (e) { e->ck_at = 0; e->samp/    if (e) { e->samp/' 'a half-done check goes on after the texture was made anew'
mutant steps $G 's/    left\[sampled\] -= k; e->ck_at += k;/    left[sampled] -= k; e->ck_at = (uint32_t)n;/' 'only the first part is looked at'
mutant steps $G 's/ || g_vc.check_frame == frame + 1)) {/)) {/' 'lists compared together again'
mutant show $S 's/#define GXS_WAIT_MAX 1/#define GXS_WAIT_MAX 3/' 'three pictures may wait for the screen'
mutant log $F 's/    memset(&l->h\[was ^ 1u\], 0, sizeof l->h\[0\]);/    ;/' 'the frame log keeps the ones before'
mutant log $F 's/h->worst\[k - 1\].ms < r->ms/h->worst[k - 1].ms > r->ms/' 'the longest frames in the wrong order'
mutant cx wii_cx.h 's/ >> 8;/ >> 7;/' 'size of packed data: wrong shift'
mutant cx wii_cx.h 's/return n ? n : __builtin_bswap32(w1);/return n;/' 'size of packed data: the long form is not known'
wait
cat $(ls $W/r* | sort -V); ! cat $W/r* | grep -q "MISSED\|FAIL"
