#!/bin/sh
# Mutation check of test_wii_gx_vtx.py: builds gx_replay with one deliberate bug in wii_gx.c's fast vertex path
# each and expects the test to FAIL on every one (a crash counts as caught). ~20 s per mutant.
# Not a mutant: efb_copy's g_vgen++ (every EFB copy also sets state_dirty, and update_state bumps g_vgen before the
# next draw: removing it changes nothing; it stays as a guard).
#   sh tools/mutate_gx_vtx.sh [DRAWS]   (default 2500 random draws per run; ONLY=text: only those mutants)
cd "$(dirname "$0")/.." || exit 1
T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT
N=${1:-2500}
caught=0; missed=0
mutant() {   # name sed-expression (applied to wii_gx.c); ONLY=text runs only the mutants whose name has it
    case "$1" in *"${ONLY:-}"*) ;; *) return ;; esac
    mkdir -p "$T/tools"
    cp wii_gx.c wii_gx.h wii_gx_soft.c wii_gx_soft.h "$T"/ && cp tools/gx_replay.c tools/gx_tev_ref.h "$T/tools/"
    before=$(md5sum "$T/wii_gx.c")
    sed -i "$2" "$T/wii_gx.c"
    if [ "$before" = "$(md5sum "$T/wii_gx.c")" ]; then echo "ANCHOR MISSING: $1"; missed=$((missed + 1)); return; fi
    if ! cc -std=gnu11 -O2 -o "$T/gx_replay" "$T/tools/gx_replay.c" "$T/wii_gx.c" "$T/wii_gx_soft.c" -lm 2>"$T/err"; then
        echo "BUILD FAILED: $1"; head -5 "$T/err"; missed=$((missed + 1)); return
    fi
    if python3 test_wii_gx_vtx.py --replay "$T/gx_replay" --draws "$N" >"$T/out" 2>&1; then
        echo "MISSED: $1"; missed=$((missed + 1))
    else
        echo "caught: $1 ($(grep -m1 'FAIL' "$T/out" | cut -c1-110))"; caught=$((caught + 1))
    fi
}
mutant 'first component not scaled'            's#            if (f != 4) x \*= sc;\n            o\[j\] = x;#XX#;s#            if (f != 4) x \*= sc;#            if (f != 4 \&\& j) x *= sc;#'
mutant '8-bit index read from the next byte'   's#src\[k\] = base + (size_t)vp\[k\]\[off\] \* st;#src[k] = base + (size_t)vp[k][off + 1] * st;#'
mutant '16-bit index read as 8 bits'           's#src\[k\] = base + (size_t)be16(vp\[k\] + off) \* st;#src[k] = base + (size_t)vp[k][off] * st;#'
mutant 'missing components set to 1'           's#for (unsigned j = cnt; j < ostr; j++) o\[j\] = 0.0f;#for (unsigned j = cnt; j < ostr; j++) o[j] = 1.0f;#'
mutant 'normal scales swapped'                 's#fi->sc = f <= 1 ? 1.0f / 64.0f : 1.0f / 16384.0f;#fi->sc = f <= 1 ? 1.0f / 16384.0f : 1.0f / 64.0f;#'
mutant 'RGB8 colors alpha 254'                 's#o\[k\]\[2\] = src\[k\]\[2\]; o\[k\]\[3\] = 255; }#o[k][2] = src[k][2]; o[k][3] = 254; }#'
mutant 'RGBA8 colors: 3 bytes copied'          's#if (it->f == 5) for (unsigned k = 0; k < n; k++) memcpy(o\[k\], src\[k\], 4);#if (it->f == 5) for (unsigned k = 0; k < n; k++) memcpy(o[k], src[k], 3);#'
mutant 'per-vertex position matrix ignored'    's#        if (pvpn) memcpy(m, \&G.xfm\[FS.pn\[k\] \* 4\], sizeof m);#        if (0) memcpy(m, \&G.xfm[FS.pn[k] * 4], sizeof m);#'
mutant 'ortho z offset subtracted'             's#cz = p4 \* v2 + p5; cw = 1.0f; }#cz = p4 * v2 - p5; cw = 1.0f; }#'
mutant 'depth divided by 2^24'                 's#        o\[k\].pos\[2\] = -(cz \* sz + cw \* oz) / 16777215.0f;#        o[k].pos[2] = -(cz * sz + cw * oz) / 16777216.0f;#'
mutant 'alpha from the color part'             's#o\[k\].col\[2\] = rgb\[2\]; o\[k\].col\[3\] = a\[3\];#o[k].col[2] = rgb[2]; o[k].col[3] = rgb[3];#'
mutant 'vertex ambient ignored'                's#c\[j\] = fast_amb(rgb\[j\], P->amb_vtx\[0\] ? fast_amb_a(vc\[k\]\[j\]) : P->amb_a\[0\]\[j\]);#c[j] = fast_amb(rgb[j], P->amb_a[0][j]);#'
mutant 'lights taken as ambient only'          's#{ P->fast = 0; continue; }   /\* lights: the reference \*/#{ continue; }#'
mutant 'input form ignored'                    's#        if (!inform) i2 = 1.0f;#        if (0) i2 = 1.0f;#'
mutant 'no stq: q 0 instead of 1'              's#float r2 = stq ? m\[8\] \* i0 + m\[9\] \* i1 + m\[10\] \* i2 + m\[11\] \* i3 : 1.0f;#float r2 = stq ? m[8] * i0 + m[9] * i1 + m[10] * i2 + m[11] * i3 : 0.0f;#'
mutant 'dual matrix 4th column dropped'        's#const float a = m2\[0\] \* r0 + m2\[1\] \* r1 + m2\[2\] \* r2 + m2\[3\] \* 1.0f;#const float a = m2[0] * r0 + m2[1] * r1 + m2[2] * r2;#'
mutant 'negative q replaced'                   's#const float q = fabsf(r2) > 1e-9f ? r2 : 1e-9f;#const float q = r2 > 1e-9f ? r2 : 1e-9f;#'
mutant 'texture size scale: t by the s factor' 's#if (has_tx) { s \*= tx0; t \*= tx1; }#if (has_tx) { s *= tx0; t *= tx0; }#'
mutant 'per-vertex texture matrix ignored'     's#        if (pvtm) memcpy(m, \&G.xfm\[tmv\[k\] \* 4\], (stq ? 12 : 8) \* sizeof(float));#        if (0) memcpy(m, \&G.xfm[tmv[k] * 4], (stq ? 12 : 8) * sizeof(float));#'
mutant 'TEXMTX item marks unit 0 only'         's#case IT_TEXMTX: pvtm\[it->attr \& 7\] = 1; continue;#case IT_TEXMTX: pvtm[0] = 1; continue;#'
mutant 'normalize case built without normalize' 's#    FAST_TEX_CASE(FSRC_NRM, 1, 1, 1, 1, 0)#    case FAST_TEX_KEY(FSRC_NRM, 1, 1, 1, 1, 0): fast_tex_pass(U, u, n, o, FSRC_NRM, 1, 1, 1, 0, 0); break;#'
mutant 'missing texcoord not zeroed'           's#for (int t = 0; t < 8; t++) if (P->zero_tex\[t\]) memset(FS.tex\[t\], 0, n \* sizeof FS.tex\[t\]\[0\]);#(void)0;#'
mutant 'missing normal (0,0,0)'                's#FS.nrm\[k\]\[0\] = 0; FS.nrm\[k\]\[1\] = 0; FS.nrm\[k\]\[2\] = 1; }#FS.nrm[k][0] = 0; FS.nrm[k][1] = 0; FS.nrm[k][2] = 0; }#'
mutant 'missing position not zeroed'           's#if (!P->has_pos) memset(FS.pos, 0, n \* sizeof FS.pos\[0\]);#(void)0;#'
mutant 'plan kept across CP writes'            '/G.cp\[reg\] = be32(buf + o + 2); o += 6;/{n;s#            g_vgen++;#            ;#}'
mutant 'plan kept across XF register writes'   's#    if (addr + cnt > 0x1000) g_vgen++; #    if (0) g_vgen++; #'
mutant 'plan kept across update_state'         's#    g_vgen++;                                    /\* map, unit_div, textures \*/#    ;#'
mutant 'per-draw range check skipped'          's#if (it->mode \&\& !it->span_ok) {          /\* only the run.s indices \*/#if (0) {#'
mutant 'color channel 1 read as 0'             's#P->rgb_vtx = (r0 \& 1) \&\& has_col\[ch\]; P->a_vtx = (r1 \& 1) \&\& has_col\[ch\];#P->rgb_vtx = (r0 \& 1) \&\& has_col[0]; P->a_vtx = (r1 \& 1) \&\& has_col[0];#'
# draw runs (consecutive draws of one format = one backend draw)
mutant 'run indices without the segment base'  's#o = seg_indices(o, seg\[i\].prim, seg\[i\].count, (unsigned)b);#o = seg_indices(o, seg[i].prim, seg[i].count, 0u);#'
mutant 'segment base not advanced'             's#for (int i = 0, b = 0; i < ns; b += seg\[i\].count, i++) {#for (int i = 0, b = 0; i < ns; i++) {#'
mutant 'run across vertex formats'             's#(buf\[q\] \& 0x80) \&\& (buf\[q\] \& 7) == fmt)#(buf[q] \& 0x80))#'
mutant 'every segment the first one.s prim'    's#seg\[ns\].prim = buf\[q\] \& 0xF8u;#seg[ns].prim = buf[o] \& 0xF8u;#'
mutant 'no run vertex limit (u16 wraps)'       's#^\#define RUN_VERTS 8192u#\#define RUN_VERTS 1000000u#'
mutant 'a draw over the limit waits forever'   's#(ns \&\& total + c > RUN_VERTS)#(total + c > RUN_VERTS)#'
mutant 'run takes a draw not yet received'     's#if (q + 3 + need > n || (ns \&\& total + c > RUN_VERTS)) break;#if (ns \&\& total + c > RUN_VERTS) break;#'
mutant 'reference path: all from segment 0'    's#read_vertex(rd, seg\[i\].p + (size_t)k \* rd->size, \&rv);#read_vertex(rd, seg[0].p + (size_t)(k % seg[0].count) * rd->size, \&rv);#'
mutant 'fast gather drops a segment.s 1st vertex' 's#if (sk == seg\[si\].count) { si++; sk = 0; continue; }#if (sk == seg[si].count) { si++; sk = 1; continue; }#'
mutant 'vertex stat counts the first draw'     's#    G.stats.verts += total;#    G.stats.verts += seg[0].count;#'
mutant 'lines drawn as strips'                 's#if (in\[i\].prim >= 0xA8) { G.stats.approx\[WII_GX_APPROX_PRIM\]++; continue; }#if (in[i].prim >= 0xA8) { G.stats.approx[WII_GX_APPROX_PRIM]++; }#'
echo "$caught caught, $missed missed"
[ "$missed" -eq 0 ]
