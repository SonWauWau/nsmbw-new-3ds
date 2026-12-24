#!/bin/sh
# Mutation check of test_wii_gx.py: builds gx_replay copies with one deliberate bug each (texture decode, lerp
# mapping, compare mode, indirect bake, combiner buffer, half-size EFB copy, texture cache) and expects test_wii_gx.py to FAIL on
# every one. Slow (~1 min per mutant), so not part of run_all_tests.sh.  sh tools/mutate_gx.sh
cd "$(dirname "$0")/.." || exit 1
T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT
caught=0; missed=0
mutant() {   # name file sed-expression (the test's texture-poke section runs with --cases 60 too)
    mkdir -p "$T/tools"; cp wii_gx.c wii_gx_texfast.h wii_gx_soft.c wii_gx.h wii_gx_soft.h "$T"/; cp tools/gx_replay.c tools/gx_tev_ref.h "$T/tools"/
    before=$(md5sum "$T/$2")
    sed -i "$3" "$T/$2"
    if [ "$before" = "$(md5sum "$T/$2")" ]; then echo "ANCHOR MISSING: $1"; missed=$((missed + 1)); return; fi
    if ! cc -std=gnu11 -O2 -o "$T/gx_replay" "$T/tools/gx_replay.c" "$T/wii_gx.c" "$T/wii_gx_soft.c" -lm 2>"$T/err"; then
        echo "BUILD FAILED: $1"; cat "$T/err"; missed=$((missed + 1)); return
    fi
    if python3 test_wii_gx.py --replay "$T/gx_replay" --cases 60 >"$T/out" 2>&1; then
        echo "MISSED: $1"; missed=$((missed + 1))
    else
        echo "caught: $1 ($(grep -c '^FAIL' "$T/out") failures)"; caught=$((caught + 1))
    fi
}
mutant 'RGB5A3 alpha /8 instead of /7'      wii_gx.c      's|o\[3\] = (uint8_t)(((v >> 12) \& 7) \* 255 / 7)|o[3] = (uint8_t)(((v >> 12) \& 7) * 255 / 8)|'
mutant 'lerp a and b swapped'                wii_gx.c      '0,/out\[0\].func = PICA_INTERPOLATE; out\[0\].in\[0\] = b; out\[0\].in\[1\] = a;/s//out[0].func = PICA_INTERPOLATE; out[0].in[0] = a; out[0].in[1] = b;/'
mutant 'compare: first stage x2 not x4'      wii_gx.c      's|            out\[0\].scale = 2;|            out[0].scale = 1;|'
mutant 'indirect bake scale 2^(s-16)'        wii_gx.c      's|ldexp(1.0 / 8.0, (int)sc - 17)|ldexp(1.0 / 8.0, (int)sc - 16)|'
mutant 'combiner buffer never updated'       wii_gx.c      's#out->buf_upd_rgb |= (uint8_t)(1u << p);#out->buf_upd_rgb |= 0;#'
mutant 'half EFB copy not halved'            wii_gx_soft.c 's|st = c->half ? 2 : 1;|st = 1;|'
mutant 'texture: no periodic full hash'      wii_gx.c      's|#define TEX_FULL_EVERY 32|#define TEX_FULL_EVERY 100000|'
mutant 'texture: sample ignores the data'    wii_gx.c      's#uint32_t w; memcpy(&w, p + 4 \* (k \* step + (k \* 7) % (step ? step : 1)), 4);#uint32_t w = (uint32_t)k; (void)p; (void)step;#'
mutant 'texture: no new storage on a format change' wii_gx.c 's#e->tex.h != th2 || e->tex.fmt != pf) {#e->tex.h != th2) {#'
mutant 'texture: failed allocation cached'   wii_gx.c      's#    if (e \&\& !e->tex.handle \&\& G.be.tex_alloc) e->hash = e->samp = 0, e->checked_frame = 0;#    /* no retry */#'
echo "$caught caught, $missed missed"
[ "$missed" -eq 0 ]
