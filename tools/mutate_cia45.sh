#!/bin/bash
# Faults put into copies of the CIA 45 changes (smaller levels of textures that repeat, order of the vertices, the two windows onto the EFB, two
# textures a copy address, the CPU's counters, the optimizer's calling convention); each must be caught.   bash tools/mutate_cia45.sh [noopt]
# (~1 min; the optimizer's mutants run made-up programs, another ~6)
cd "$(dirname "$0")/.." || exit 1
R=$PWD; W=$(mktemp -d); trap 'rm -rf "$W"' EXIT; J=${JOBS:-8}
mkdir -p $W/base; cp wii_*.h wii_*.c 3ds/launcher/source/gx_efbwin.h 3ds/launcher/source/cpu_count.h test_wii_gx_seam.c test_xf_order.c test_gx_efbwin.c test_wii_gx_copyroom.c test_cpu_count.c $W/base/ || exit 1
run() { G="gcc -std=gnu11 -O2 -w -I."; case $1 in
  seam) $G test_wii_gx_seam.c wii_gx.c -lm -o t 2>err || return 9 ;;
  order) $G test_xf_order.c wii_gx.c -lm -o t 2>err || return 9 ;;
  win) $G test_gx_efbwin.c -lm -o t 2>err || return 9 ;;
  room) $G test_wii_gx_copyroom.c wii_gx.c -lm -o t 2>err || return 9 ;;
  cpu) mkdir -p 3ds/launcher/source; cp cpu_count.h 3ds/launcher/source/; $G test_cpu_count.c -o t 2>err || return 9 ;;
  opt) timeout 600 python3 test_ppc_opt_fuzz.py 14 1; return ;;                      # (code that does not compile counts as caught)
esac; timeout 100 ./t; }
n=0
one() { # suite file sed-expression what
  D=$W/m$n; cp -r $W/base $D; cd $D || exit 1
  if [ $1 = opt ]; then mkdir -p tools ppc 3ds/launcher; cp $R/tools/*.py tools/; cp $R/nsmbw_hle.cpp $R/test_ppc_opt_fuzz.py .; cp $R/ppc/ppc_context.h $R/ppc/ppc_config.h ppc/; cp $R/3ds/launcher/func_order.txt $R/3ds/launcher/branch_hints.txt 3ds/launcher/; fi
  if [ -n "$2" ]; then cp $2 save; sed -i "$3" $2; if cmp -s save $2; then echo "FAIL: mutant did not change anything: $4" >$W/r$n; return; fi; fi
  run $1 >out 2>&1; r=$?
  if [ $r = 9 ]; then echo "FAIL: does not compile: $4 $(head -c 200 err)" >$W/r$n
  elif [ -z "$2" ]; then [ $r = 0 ] && echo "ok: $1 passes without a fault" >$W/r$n || echo "FAIL: $1 does not pass without a fault: $(tail -1 out)" >$W/r$n
  elif [ $r != 0 ]; then echo "caught: $4" >$W/r$n; else echo "MISSED: $4" >$W/r$n; fi
  cd $W; rm -rf $D
}
mutant() { n=$((n + 1)); (one "$@") 2>/dev/null & [ $((n % J)) = 0 ] && wait; }
for s in seam order win room cpu; do mutant $s "" "" ""; done
G=wii_gx.c; O=wii_xf_order.h; E=gx_efbwin.h; C=cpu_count.h; P=tools/ppc_opt.py
mutant seam $G 's/last = ((axis ? h : w) - 1) \/ n \* n;/last = 0;/' 'an edge compared with itself: no seam is ever seen'
mutant seam $G 's/(a\[k\] > b\[k\] ? a\[k\] - b\[k\] : b\[k\] - a\[k\]) > WII_GX_SEAM_TOL/a[k] > b[k] + WII_GX_SEAM_TOL/' 'only seams that get darker'
mutant seam $G 's/m |= ((k == 3 ? 1u : 0u) | 1u << WII_GX_SEAM_ANY) << axis;/m |= ((k == 3 ? 1u : 0u) | 1u << WII_GX_SEAM_ANY) << !axis;/' 'the seams of the other direction'
mutant order $O 's/if (a == b || a == c || b == c) continue;/if (a == b || a == c) continue;/' 'a triangle without area stays'
mutant order $O 's/idx\[n\] = a; idx\[n + 1\] = b; idx\[n + 2\] = c;/idx[n] = b; idx[n + 1] = a; idx[n + 2] = c;/' 'the triangles show their other side'
mutant order $O 's/perm\[n++\] = (uint16_t)v; }/perm[n++] = (uint16_t)i; }/' 'the vertices of other places'
mutant order $O 's/            if (o->done\[t\]) continue;/            ;/' 'a triangle drawn three times'
mutant order $O 's/if (o->live\[next\]) best = (int)next; next++;/next++;/' 'what is not joined to the first triangle is lost'
mutant win $E 's/hi <= GXW_ROWS - 1/hi <= GXW_ROWS + 1/' 'the filter reads a row above the texture'
mutant win $E 's/lo >= top + 1/lo >= top - 1/' 'the filter reads a row below the texture'
mutant win $E 's/(pix_h - rows - first) \* row_bytes/first * row_bytes/' 'the windows change places'
mutant room $G 's/if (wii_gx_opt_copy_two \&\& !was.px/if (0 \&\& !was.px/' 'one texture an address: World 2 makes two anew in every frame (CIA 44)'
mutant room $G 's/if (again) { G.stats.efb_tex_bytes -= (uint64_t)o->w \* o->h \* 4;/if (again) {/' 'the memory of a texture taken up again counts twice'
mutant cpu $C 's/    if (c->awake) for/    for/' 'the time the game sleeps counts'
mutant cpu $C 's/        if (a\[2\] == b\[2\]) { io->close(); return -1; }/        ;/' 'a machine that does not count: a row of zeros'
mutant cpu $C 's/if (++c->turn == CC_PAIRS \* CC_ROUNDS) { c->on = 0; io->close(); return 1; }/if (++c->turn == CC_PAIRS * CC_ROUNDS) { c->on = 0; return 1; }/' 'the counters stay taken'
mutant cpu $C 's/    uint32_t v\[3\]; io->read(v);$/    uint32_t v[3] = {0};/' 'the first turn of a pair counts from 0'
wait
if [ "$1" != noopt ]; then
J=3; mutant opt "" "" ""
mutant opt $P 's/need = L & (mu\[g\] | (yd\[g\] & ~md\[g\] & after\[i\]))/need = L \& (mu[g] \& ~G(6) | (yd[g] \& ~md[g] \& after[i]))/' 'r6 is not handed over'
mutant opt $P 's/t = tu\[n\] | q.retbit & ~md\[n\]/t = tu[n]/' 'the old value is the result on some way'
mutant opt $P 's/    if me: keep &= ~(me.retbit | mine & G(1))/    if me: keep \&= ~(me.retbit | mine)/' 'changed parameters are not written back'
mutant opt $P 's/sig\[c\].r1 = True/sig[c].r1 = False/' 'r1 of the entry'
mutant opt $P 's/^                need.add(n)$/                pass/' 'a function with something on the stack counts as one without'
wait
fi
cat $(ls $W/r* | sort -V); ! cat $W/r* | grep -q "MISSED\|FAIL"
