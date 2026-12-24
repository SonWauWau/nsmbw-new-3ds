#!/bin/bash
# Faults put into copies of the CIA 40 changes (work that changes nothing is left out, two frames at a time, scissor); each must be
# caught by its test. JOBS=6 at a time (~5 min for all).   tools/mutate_cia40.sh [only this suite: skip map frames drop state]
cd "$(dirname "$0")/.." || exit 1
# WHAT=regex: only the faults whose name has it; SEEDS, FRAMES of the skip suite
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT; J=${JOBS:-6}; ONLY=$1
. ./devkit_env.sh >/dev/null 2>&1; ROOT=$PWD
mkdir -p $W/base/3ds/launcher/source $W/base/tools $W/base/build
cp wii_*.c wii_*.h test_gx_skip.sh test_gx_skip_make.c test_wii_efb_map.c test_gx_frames.c test_wii_gx_drop.c test_wii_gx_state.c test_wii_gx_cache.c devkit_env.sh $W/base/
cp 3ds/launcher/source/*.h 3ds/launcher/source/gx_xf.v.pica $W/base/3ds/launcher/source/; cp tools/*.h tools/gx_replay.c tools/build_gx_replay.sh $W/base/tools/
run() { case $1 in
  skip) sh tools/build_gx_replay.sh >err 2>&1 || return 9; STOP=1 bash test_gx_skip.sh ${SEEDS:-64} ${FRAMES:-60} ;;
  drop) gcc -std=c11 -O2 -w -I. wii_gx.c test_wii_gx_drop.c -lm -o t 2>err || return 9; ./t ;;
  state) gcc -std=c11 -O2 -w -I. wii_gx.c test_wii_gx_state.c -lm -o t 2>err || return 9; ./t ;;
  map) gcc -std=c11 -O2 -w -I. test_wii_efb_map.c -o t 2>err || return 9; ./t ;;
  frames) gcc -std=c11 -O2 -w -I3ds/launcher/source test_gx_frames.c -lm -o t 2>err || return 9; ./t ;;
esac; }
n=0
one() { # suite file sed-expression what
  D=$W/m$n; cp -r $W/base $D; cd $D || exit 1
  if [ -n "$2" ]; then cp $2 save; sed -i "$3" $2; if cmp -s save $2; then echo "FAIL: mutant did not change anything: $4" >$W/r$n; return; fi; fi
  run $1 >out 2>&1; r=$?
  if [ $r = 9 ]; then echo "FAIL: does not compile: $4 $(head -c 200 err)" >$W/r$n
  elif [ -z "$2" ]; then [ $r = 0 ] && echo "ok: $1 passes without a fault" >$W/r$n || echo "FAIL: $1 does not pass without a fault: $(tail -1 out)" >$W/r$n
  elif [ $r != 0 ]; then echo "caught: $4" >$W/r$n; else echo "MISSED: $4" >$W/r$n; fi
  rm -rf $D
}
mutant() { [ -n "$ONLY" ] && [ "$ONLY" != "$1" ] && return; [ -n "$WHAT" ] && [ -n "$2" ] && ! [[ $4 =~ $WHAT ]] && return; n=$((n + 1)); (one "$@") & [ $((n % J)) = 0 ] && wait; }
for s in skip map frames drop state; do mutant $s "" "" ""; done
G=wii_gx.c
mutant skip $G 's/) h = mix64(h, hash_bytes((const uint8_t\*)e->rows\[r\], sizeof e->rows\[0\] \* 3));/) ;/' 'name of a run without its matrix'
mutant skip $G 's/        h = mix64(h, t->tex->id); h = mix64/        h = mix64/' 'name of a run without its textures'
mutant skip $G 's/    h = mix64(h, hash_bytes(e->data, bytes));/    ;/' 'name of a run without its vertices'
mutant skip $G 's/    uint64_t h = mix64(shape, g_tev_name);/    uint64_t h = shape;/' 'name of a run without its TEV stages'
mutant skip $G 's/    h = mix64(h, hash_bytes(&st->blend_on, .*$/    ;/' 'name of a run without blending and depth'
mutant skip $G 's/h64 = mix64(h64, (uint64_t)rgb << 32 | a); h64 = mix64(h64, z);/;/' 'name of a rectangle without the ground under it'
mutant skip $G 's/        if (!stays) { from = i; no_rgb = 1; no_a = q->solid_a; }/        from = i; no_rgb = no_a = 1;/' 'what shines through is forgotten'
mutant skip $G 's/            if (wii_gx_efb_anew) g_clr.left_out = 1;/            ;/' 'the EFB was cleared between two frames, nobody is told (gx_res.h)'
mutant skip $G 's/ && e->tex.w == efb_row((unsigned)c->w);/;/' 'a part is copied into a texture that has just been made'
mutant skip $G 's/    if (m == &g_meant && g_nleft) left_gone(x0, y0, x1, y1);/    ;/' 'what is left in the EFB keeps its name when drawn over'
mutant skip $G 's/    if (m == &g_meant && g_nleft && (c->clear_rgb || c->clear_a)) left_gone/    if (0) left_gone/' 'what is left in the EFB keeps its name when cleared'
mutant skip $G 's/^    efb_drawn(&g_meant, st, sc\[0\], sc\[1\], sc\[2\], sc\[3\]);/    ;/' 'draws do not end what is known of the EFB'
mutant skip $G 's/    const int keeps = st->blend_on && !st->zwrite && /    const int keeps = st->blend_on \&\& /' 'invisible draws that write the depth are left out'
mutant skip $G 's/case PICA_EQUAL: return ref == 0;/case PICA_EQUAL: return 0;/' 'alpha 0 fails the test a == 0'
mutant skip $G 's/        if (r\[2\] <= r\[0\]) memcpy(r, old, sizeof r);/        if (0) ;/;s/        else { r\[0\] = r\[0\] < old/        else if (0) { r[0] = r[0] < old/' 'the old part of a copy is not wiped'
mutant skip $G 's/    G.state_dirty = 1;                           \/\* the next run has its own scissor again \*\//    ;/' 'the cut scissor stays'
mutant skip $G 's/        parts |= hit && !q->gone;/        ;/' 'a clear leaves a part of a waiting run'
mutant skip $G 's/want\[i\] = 0; g_held\[i\]->drawn = 1; continue;/want[i] = 0; continue;/' 'a hidden run comes on top later'
mutant skip $G 's/want\[i\] = want\[k\] && held_in(e, .*$/;/' 'a run is drawn without those under it'
mutant skip $G 's/            if (fmt == 7) rgb = a \* 0x010101u;/            ;/' 'an alpha copy of one colour keeps the red'
mutant skip $G 's/^    else if (reg == 0x52) { G.state_dirty = 1; efb_copy(val); }/    else if (reg == 0x52) efb_copy(val);/;s/^    G.state_dirty = 1;  *\/\* a bound texture may have been replaced \*\//    ;/' 'states do not see that a copy has one colour now'
mutant skip $G 's/^                held_draw_with(&e->tex);/                ;/' 'a copy replaces a texture that a waiting run reads'
mutant skip $G 's/    if (!drawn) copy_left_out(&c);/    ;/;s/            if (g_meant.val\[k\]\[s\] != v\[k\]) efb_map_forget(&g_meant, k, s);/            ;/;s/            if (g_now.val\[k\]\[s\] != v\[k\]) efb_map_forget(&g_now, k, s);/            ;/' 'a left-out frame changes nothing in the EFB'
mutant skip $G 's/    return k->solid_rgb && (k->solid_a || !e->st.write_a) && /    return k->solid_rgb \&\& /' 'a run without alpha hides one with it'
mutant skip $G 's/        if (name) name = mix64(name, (uint64_t)c->fmt << 1 .*$/        ;/' 'a copy in another format is the same'
mutant skip $G 's/ need_z |= !z_open(&q->st);/ ;/' 'the depth under the runs is not looked at'
mutant skip $G 's/    if (st->write_a) efb_map_drawn(m, EFB_A, /    if (0) efb_map_drawn(m, EFB_A, /' 'alpha writes are not marked'
mutant skip $G 's/    if (st->zwrite) efb_map_drawn(m, EFB_Z, /    if (0) efb_map_drawn(m, EFB_Z, /' 'depth writes are not marked'
M=wii_efb_map.h
mutant map $M 's/        if (hi > x1) x1 = hi;/        ;/' 'the rest that is not clear is too narrow'
mutant map $M 's/    if (whole) {/    if (0) {/' 'cells partly under a clear count as cleared'
mutant map $M 's/m->is\[kind\]\[0\]\[r\] &= ~b; m->is\[kind\]\[1\]\[r\] &= ~b;/m->is[kind][0][r] \&= ~b;/' 'a draw does not end the second value'
# what is remembered between draws and frames: every part of its key
mutant skip $G 's/^    h = mix64(h, hash_bytes((const uint8_t\*)&e->st.sc_x0, 8));/    ;/' 'shape of a run without its scissor'
mutant skip $G 's/^    h = mix64(h, view_id());/    ;/' 'shape of a run without its view'
mutant skip $G 's/^    h = mix64(h, hash_bytes((const uint8_t\*)x->pscale, .*$/    ;/' 'shape of a run without its scale and colour'
mutant skip $G 's/^    if (b->key != key) {/    if (!b->key) {/' 'the box of another shape'
mutant skip $G 's/ && g_known\[i\].in == in) return g_known/) return g_known/;s/ ^ in \* 0x9E3779B1u >> 20) % 128;/) % 128;/' 'what a combiner makes of other textures'
mutant skip $G 's/g_known\[i\].set && g_known\[i\].name == g_tev_name && /g_known[i].set \&\& /;s/((uint32_t)g_tev_name ^ (uint32_t)(g_tev_name >> 32) ^ in/(in/' 'what another combiner makes of the same textures'
mutant skip $G 's/^    for (unsigned r = 0; r < WII_GX_XF_ROWS; r++) if (e->reads.*$/    ;/' 'a waiting run is drawn with the matrices of today'
mutant skip $G 's/^    memcpy(g_xf_dirty, e->reads, sizeof g_xf_dirty);/    memset(g_xf_dirty, 0, sizeof g_xf_dirty);/' 'the matrices of today are not sent again after a waiting run'
mutant state $G 's/^    w\[n++\] = view_id(); /    /' 'plan key without the view'
mutant state $G 's/^    w\[n++\] = G.xf\[0x1018\]; w\[n++\] = G.xf\[0x1019\];/    ;/' 'plan key without the matrix indices'
mutant state $G 's/^    for (unsigned a = 0x1009; a <= 0x1012; a++) w/    for (unsigned a = 0x1009; a <= 0x1011; a++) w/' 'plan key without the dual texgen switch'
mutant state $G 's/^    for (unsigned a = 0x1009; a <= 0x1012; a++) w/    for (unsigned a = 0x100F; a <= 0x1012; a++) w/' 'plan key without the colours and lights'
mutant state $G 's/w\[n++\] = G.xf\[0x1040 + i\]; w\[n++\] = G.xf\[0x1050 + i\];/;/' 'plan key without the texgens'
mutant state $G 's/        w\[n++\] = G.cp\[0xA0 + arr\]; w\[n++\] = G.cp\[0xB0 + arr\];/        w[n++] = G.cp[0xB0 + arr];/' 'plan key without the arrays'
mutant state $G 's/w\[n++\] = G.cp\[0xA0 + arr\]; w\[n++\] = G.cp\[0xB0 + arr\];/w[n++] = G.cp[0xA0 + arr];/' 'plan key without the strides'
mutant state $G 's/^    for (int i = 0; i < 5; i++) w\[n++\] = rd->key\[i\];/    ;/' 'plan key without the vertex format'
mutant state $G 's/^        w\[n++\] = i; memcpy(w + n, G.unit_div\[u\], 8); n += 2;/        memcpy(w + n, G.unit_div[u], 8); n += 2;/' 'plan key without the texcoords'
mutant state $G 's/^        w\[n++\] = i; memcpy(w + n, G.unit_div\[u\], 8); n += 2;/        w[n++] = i;/' 'plan key without the scale of a baked indirect stage'
mutant state $G 's/w\[n++\] = (uint32_t)G.map.ras_chan; //' 'plan key without the colour channel'
mutant state $G 's/G_dc = e->p.dc; g_dc_view = g_view_gen;/;/' 'a plan found again without its draw constants'
mutant state $G 's/if (v\[i\].id && wii_words_same(v\[i\].w, w, 17)) return/if (v[i].id) return/' 'every view is the same'
mutant drop $G 's/        if (nrm) key = mix64(key, normal_key(.*$/        ;/' 'colours of left-out textures: key without the normals'
mutant drop $G 's/^        key = mix64(key, hash_bytes((const uint8_t\*)&G.xfm\[row \* 4\], 48));/        ;/' 'colours of left-out textures: key without the matrix'
mutant drop $G 's/^\( *const uint32_t w\[9\] = .*\) t->px_gen,$/\1 0,/' 'colours of left-out textures: key without the content of a copy'
mutant drop $G 's/(uint32_t)t->id, (uint32_t)(t->id >> 32)/0, 0/' 'colours of left-out textures: key without the content in RAM'
mutant drop $G 's/<< 17, m0, /<< 17, 0, /' 'colours of left-out textures: key without the wrap mode'
mutant drop $G 's/    uint64_t key = hash_bytes((const uint8_t\*)avg, sizeof avg);/    uint64_t key = 1;/' 'colours of left-out textures: key without the mean colours'
mutant drop $G 's/^        if (tm >= 8 || (G.xf\[0x1040 + tc\] >> 4 & 7) || (G.xf\[0x1040 + tc\] >> 7 & 31) != 1) continue;     .*$/        continue;/' 'a light map read by the normals gets its mean colour'
F=3ds/launcher/source/gx_frames.h
mutant frames $F 's/return f->sent & 1u; }/return 0; }/' 'both pictures in the same memory'
mutant frames $F 's/ || done < f->at\[k % GXF_RING\]) return 0;/) return 0;/' 'a picture is shown before it is complete'
mutant frames $F 's/    f->at\[n % GXF_RING\] = at;/    f->at[0] = at;/' 'the wrong picture is waited for'
mutant frames $F 's/since_first < since_last_done ? since_first : since_last_done, left/since_first, left/' 'the time a picture waited for the one before it counts'
C=3ds/launcher/source/gx_scissor.h
mutant frames $C 's/r = (x1 \* pw + 639) \/ 640/r = x1 * pw \/ 640/' 'the scissor cuts a pixel column off'
mutant frames $C 's/down = (y1 \* ph + 527) \/ 528/down = y1 * ph \/ 528/' 'the scissor cuts a pixel row off'
mutant frames $C 's/(flip ? up : ph - down)/up/' 'the scissor counts from the wrong side'
wait
cat $(ls $W/r* | sort -V); total=$(cat $W/r* | grep -vc '^ok\|without a fault:'); miss=$(cat $W/r* | grep -c '^MISSED\|^FAIL')
echo "$total faults, $miss not caught"; [ $miss = 0 ]
