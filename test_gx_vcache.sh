#!/bin/sh
# The vertex cache and the texture checks rely on the game's own cache maintenance calls (nsmbw_hle.cpp dc_range, locked cache
# DMA, disc reads -> wii_gx_touch). Real game, title + world map + Mario walking through 1-1 (a texture changes in place
# there, first at about retrace 12000; no vertex data was seen to), optimized code: every cached list and every texture is
# converted / hashed again in every frame and compared; nothing may have changed without a report. Then once with the reports
# switched off: the same comparison must find changes (else it proves nothing). Skipped without his game files / ppc_opt.
cd "$(dirname "$0")" || exit 1
for d in main.dol private_disc private_rels private_nand private_saves ppc_opt; do [ -e $d ] || { echo "SKIP: no $d"; exit 0; }; done
B=build/launcher_prof2
PPC=ppc_opt OPT=-O2 TRACE=0 EXTRA="-DWII_PS_FAST_MADD -DWII_FLAT_RAM" B=$B ./build_launcher.sh > build/test_gx_vcache_build.txt 2>&1 || { tail -5 build/test_gx_vcache_build.txt; echo "FAIL: build"; exit 1; }
run() { n=$1; stop=$2; shift 2; rm -rf build/saves_tvc_$n; cp -r private_saves build/saves_tvc_$n
  timeout 200 $B/wii_launcher main.dol --disc private_disc --rels private_rels --nand private_nand --saves build/saves_tvc_$n --turbo --timeout 180 \
    --press "A@300-1250/90,DOWN@1700:10,2@1900-2300/120,DOWN@2420:30,2@2560-2800/80,DOWN@2960-15900/200:180,2@2990-15900/90:25" --stop-at-retrace $stop --gx-null "$@" > build/test_gx_vcache_$n.txt 2>&1
  echo $? > build/test_gx_vcache_$n.rc; rm -rf build/saves_tvc_$n; }
run chk 14000 --gx-thread --gx-vc-check & run off 14000 --gx-thread --gx-vc-check --gx-no-reports & run use 5000 --gx-thread & wait
fail=0
ok() { echo "ok: $1"; }; bad() { echo "FAIL: $1"; fail=1; }
for n in chk off use; do [ "$(cat build/test_gx_vcache_$n.rc)" = 2 ] || bad "run $n: exit $(cat build/test_gx_vcache_$n.rc) (expected 2, --stop-at-retrace), build/test_gx_vcache_$n.txt"; done
num() { sed -n "s/$2/\1/p" build/test_gx_vcache_$1.txt | tail -1; }
VC='.*vertex cache: .* \([0-9]*\) compared, .*'; VS='.*vertex cache: .* \([0-9]*\) of them changed WITHOUT.*'
TC='.*texture checks: .* \([0-9]*\) hashed all the same.*'; TS='.*texture checks: .* \([0-9]*\) of them changed WITHOUT.*'
PC='.*vertex cache: .*(\([0-9]*\)\.[0-9]% of all.*'
[ "$(num chk "$VC")" -gt 1000000 ] && [ "$(num chk "$VS")" = 0 ] && ok "$(num chk "$VC") lists compared, 0 changed without a report" || bad "lists: $(grep 'vertex cache:' build/test_gx_vcache_chk.txt)"
[ "$(num chk "$TC")" -gt 500000 ] && [ "$(num chk "$TS")" = 0 ] && ok "$(num chk "$TC") textures compared, 0 changed without a report" || bad "textures: $(grep 'texture checks:' build/test_gx_vcache_chk.txt)"
[ "$(num off "$VS")" -gt 0 ] || [ "$(num off "$TS")" -gt 0 ] && ok "without the reports the comparison finds changes ($(num off "$VS") lists, $(num off "$TS") textures)" || bad "without the reports nothing was found: the comparison is blind"
[ "$(num use "$PC")" -ge 85 ] && [ "$(num use "$VS")" = 0 ] && [ "$(num use "$TS")" = 0 ] && ok "normal run: $(num use "$PC")% of the vertices from the cache" || bad "normal run: $(grep 'vertex cache:' build/test_gx_vcache_use.txt)"
[ $fail = 0 ] && echo "vertex cache / texture reports in the real game: passed" || exit 1
