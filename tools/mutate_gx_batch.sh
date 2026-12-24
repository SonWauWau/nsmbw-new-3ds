#!/bin/sh
# Mutation check of test_wii_gx_batch.c: builds the test with one deliberate bug in wii_gx_batch.c each and expects
# it to FAIL on every one (a crash counts as caught). ~3 s per mutant.  sh tools/mutate_gx_batch.sh
cd "$(dirname "$0")/.." || exit 1
T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT
caught=0; missed=0
mutant() {   # name sed-expression (applied to wii_gx_batch.c)
    cp wii_gx_batch.c wii_gx_batch.h wii_gx.h test_wii_gx_batch.c "$T"/
    before=$(md5sum "$T/wii_gx_batch.c")
    sed -i "$2" "$T/wii_gx_batch.c"
    if [ "$before" = "$(md5sum "$T/wii_gx_batch.c")" ]; then echo "ANCHOR MISSING: $1"; missed=$((missed + 1)); return; fi
    if ! cc -std=c11 -O1 -fsanitize=address -o "$T/t" "$T/wii_gx_batch.c" "$T/test_wii_gx_batch.c" 2>"$T/err"; then
        echo "BUILD FAILED: $1"; cat "$T/err"; missed=$((missed + 1)); return
    fi
    if "$T/t" 150 >"$T/out" 2>&1; then
        echo "MISSED: $1"; missed=$((missed + 1))
    else
        echo "caught: $1 ($(grep -m1 -o 'FAIL[^:]*:[0-9]*: .*\|AddressSanitizer: [a-z-]*' "$T/out" | head -1))"; caught=$((caught + 1))
    fi
}
mutant 'reserve: unsigned underflow (first version)' 's#b->vbo_used > limit || nv > limit - b->vbo_used#nv > limit - b->vbo_used#'
mutant 'indices not offset by the draw position'    's#o\[i\] = (uint16_t)(idx\[i\] + off);#o[i] = idx[i]; (void)off;#'
mutant 'rebase before the pending run is sent'      '/if (!join) {/{n;s#wii_gx_batch_flush(b);#if (need_rebase) rebase(b); wii_gx_batch_flush(b); if (0)#}'
mutant 'merge ignores the state'                    's#!memcmp(\&b->pend_st, st, sizeof \*st);#1;#'
mutant 'merge ignores the merge flag'               's#const int join = merge \&\& #const int join = #'
mutant 'never merges'                               's#const int join = merge#const int join = 0 \&\& merge#'
mutant 'quads limited like game draws'              's#if (b->vbo_cap - b->vbo_used < 4)#if (b->vbo_cap - b->vbo_used < 4 + b->reserve)#'
mutant 'quad does not flush the pending run'        '/^int wii_gx_batch_quad/,/^}/s#    wii_gx_batch_flush(b);#    /* no flush */#'
mutant 'rebase one vertex too late'                 's#b->vbo_used - b->base + nv > WII_GX_BATCH_BASE_SPAN#b->vbo_used - b->base + nv > WII_GX_BATCH_BASE_SPAN + 1#'
mutant 'quad rebase one vertex too late'            's#b->vbo_used - b->base + 4 > WII_GX_BATCH_BASE_SPAN#b->vbo_used - b->base + 4 > WII_GX_BATCH_BASE_SPAN + 1#'
mutant 'runs not aligned'                           's#const unsigned start = join ? b->ibo_used :#const unsigned start = 1 ? b->ibo_used :#'
mutant 'frame begin keeps the old base'             '/^void wii_gx_batch_begin/,/^}/{s#    b->base = 0;#    /* base kept */#;s#    b->ops->set_base(b->user, b->vbo);#    b->ops->set_base(b->user, b->vbo + b->base);#}'
mutant 'index room not checked'                     's#if (start > b->ibo_cap || ni > b->ibo_cap - start) { b->dropped_ibo++; return 0; }##'
echo "$caught caught, $missed missed"
[ "$missed" -eq 0 ]
