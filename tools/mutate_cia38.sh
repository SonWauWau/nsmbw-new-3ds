#!/bin/sh
# Faults put into copies of the CIA 38 changes (GPU start-up test, PICA rules, NaN lock); each must be caught by its test.
cd "$(dirname "$0")/.." || exit 1
R=$PWD; W=$(mktemp -d); n=0; miss=0
cp wii_*.c wii_*.h test_gx_variant.c test_wii_xf_layout.c test_wii_gx_state.c test_wii_gx_cache.c $W/; mkdir -p $W/3ds; cp 3ds/launcher/source/*.h $W/3ds/; cp -r tools $W/tools
build() { case $1 in
  var) gcc -std=c11 -O1 -w -I3ds test_gx_variant.c -o t ;;
  lay) gcc -std=c11 -O1 -w -I. wii_xf_layout.c wii_pica_vsh.c test_wii_xf_layout.c -lm -o t ;;
  state) gcc -std=c11 -O2 -w -I. wii_gx.c test_wii_gx_state.c -lm -o t ;;
esac; }
mutant() { # suite file sed-expression what
  cd $W; cp $2 save; sed -i "$3" $2
  if cmp -s save $2; then echo "FAIL: mutant did not change anything: $4"; miss=$((miss + 1)); n=$((n + 1)); cd $R; return; fi
  n=$((n + 1))
  if build $1 && timeout 60 ./t >out 2>&1; then echo "MISSED: $4"; miss=$((miss + 1)); else echo "caught: $4"; fi
  cp save $2; cd $R; }
for s in var lay state; do (cd $W && build $s && timeout 60 ./t >out 2>&1) || { echo "FAIL: $s does not pass without a fault"; exit 1; }; done
V=3ds/gx_variant.h
mutant var $V 's/while (k < GXV_N \&\& t->skip\[k\])/while (0)/' 'a way that stopped the GPU is tried again'
mutant var $V 's/if (stuck) {  /if (0) {  /' 'a stopped GPU is not noticed'
mutant var $V 's/if (open >= 0) skip\[open\] = 1;//' 'a frozen console is not blamed on the way'
mutant var $V 's/memcmp(p, "quit", 4)) { open = -1; continue; }/memcmp(p, "quit", 4)) continue;/' 'START+SELECT counts as a stop'
mutant var $V 's/mine = len - 3 == idn/mine = 1 || len - 3 == idn/' 'another build: old results kept'
mutant var $V 's/t->ref_ok = have \&\& content > 64;/t->ref_ok = have;/' 'an empty reference accepted'
mutant var $V 's/t->diff\[k\] < 2.5 \&\& t->dmax\[k\] < 48/t->diff[k] < 25 || t->dmax[k] < 48/' 'white accepted as the picture'
mutant var $V 's/#define GXV_LATE 120u/#define GXV_LATE 40u/' 'given up before the stop is noticed'
mutant lay wii_xf_layout.c 's/return n >= in->cnt \&\& n <= 4 ? (uint8_t)n : in->cnt;/return in->cnt;/' 'stride wider than the attribute (CIA 28-37)'
mutant lay wii_xf_layout.c 's/            b->stride = 16;/            b->stride = 0;/' 'stride 0 (what stopped the GPU)'
mutant lay wii_xf_layout.c 's/B->stride != off ||//' 'the rule check does not compare the stride'
mutant state wii_gx.c 's/if (__builtin_expect(nf >> 31, 0)) xf_clean(end - cnt, cnt);//' 'NaN in a matrix goes to the GPU'
mutant state wii_gx.c 's/(a < 0x600 || (a >= 0x101A \&\& a <= 0x1025)) \&\& XF_NONFINITE(v) >> 31/a < 0x600 \&\& XF_NONFINITE(v) >> 31/' 'NaN in the projection goes to the GPU'
mutant state wii_gx.c 's/#define XF_NONFINITE(v) (((v) \& 0x7F800000u) + 0x00800000u)/#define XF_NONFINITE(v) ((v) == 0x7FC00000u ? 1u << 31 : 0u)/' 'only one NaN pattern seen'
rm -rf "$W"
echo "$n faults, $miss not caught"; [ $miss = 0 ]
