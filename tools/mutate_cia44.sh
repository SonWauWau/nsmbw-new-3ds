#!/bin/bash
# Faults put into copies of the CIA 44 changes (moving tiles, values of a vertex together, copies without room, pictures left out, GPU measuring,
# tilt, collision pairs); each must be caught by its test.   bash tools/mutate_cia44.sh   (~1 min)
cd "$(dirname "$0")/.." || exit 1
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT; J=${JOBS:-8}
mkdir -p $W/base; cp wii_*.h wii_*.c 3ds/launcher/source/pad_*.h 3ds/launcher/source/gx_probe.h 3ds/launcher/source/hw_pick.h test_wii_gx_tiles.c test_wii_gx_together.c test_wii_gx_copyroom.c test_wii_drawskip.c test_gx_probe.c test_3ds_pad.c test_wii_wpad.c $W/base/
run() { G="gcc -std=gnu11 -O2 -w -I."; case $1 in
  tiles) $G test_wii_gx_tiles.c wii_gx.c -lm -o t 2>err || return 9 ;;
  tog) $G test_wii_gx_together.c wii_gx.c -lm -o t 2>err || return 9 ;;
  room) $G test_wii_gx_copyroom.c wii_gx.c -lm -o t 2>err || return 9 ;;
  skip) $G wii_irq.c test_wii_drawskip.c -o t 2>err || return 9 ;;
  probe) $G test_gx_probe.c -o t 2>err || return 9 ;;
  pad) $G test_3ds_pad.c -lm -o t 2>err || return 9 ;;
  wpad) $G wii_mem.c wii_wpad.c test_wii_wpad.c -lm -o t 2>err || return 9 ;;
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
for s in tiles tog room skip probe pad wpad; do mutant $s "" "" ""; done
T=wii_gx_tiles.h; G=wii_gx.c; K=wii_drawskip.h; P=gx_probe.h; I=pad_tilt.h; R=wii_wpad.c
mutant tiles $T 's/mix64(mix64(0x711E0000u, g_tiles.kept\[k\].name), g_tiles.kept\[k\].gen)/mix64(0x711E0000u, 7)/' 'a new coin picture taken for the old one (as found on 2026-12-23)'
mutant tiles $G 's/^    tiles_drop();//' 'the tiles stay after wii_gx_init'
mutant tiles $G 's/    if (tiles) tiles_again(e);/    ;/' 'a sheet decoded again loses its tiles'
mutant tiles $T 's/px\[y \* TILE_N + x\] = tile_5a3(c)/px[x * TILE_N + y] = tile_5a3(c)/' 'the coin turned by 90 degrees'
mutant tiles $T 's/    if (same) return;/    return;/' 'no tile is ever put'
mutant tog $G 's/in->off = rec; rec += in->size;/rec += in->size; in->off = rec;/' 'every value one place too far'
mutant tog $G 's/x->in\[i\].stride = (uint8_t)rec;/x->in[i].stride = (uint8_t)(rec + 4);/' 'a gap between two vertices'
mutant tog $G 's/in->twin = (uint8_t)(1 + share);/in->twin = (uint8_t)share;/' 'the twin of another input'
mutant tog $G 's/|| (P->xf_share\[i\] >= 0 \&\& !wii_gx_opt_together)) continue;/|| P->xf_share[i] >= 0) continue;/' 'the second copy of the normals is not written'
mutant room $G 's/ >= WII_GX_COPY_STALE/ >= 1/' 'a picture used a moment ago is given back'
mutant room $G 's/^            if (wii_gx_copy_no_room) copy_make_room();//' 'no room is made'
mutant room $G 's/(int32_t)(G.efb\[i\].used - G.efb\[old\].used) < 0)) old = i;/(int32_t)(G.efb[i].used - G.efb[old].used) > 0)) old = i;/' 'the newest of the old ones first'
mutant room $G 's/if (G.be.copy_alloc) t->handle/if (0) t->handle/' 'copies ask for memory of the CPU again'
mutant skip $K 's/late \&\& !s->skipped/late/' 'two pictures in a row left out'
mutant skip $K 's/period_ns \/ 2/period_ns * 2/' 'left out only when two pictures late'
mutant skip $K 's/ || scene != s->scene) s->drawn/) s->drawn/' 'a new scene starts with a picture left out'
mutant skip $K 's/count - s->last > WII_DRAWSKIP_GAP || //' 'a gap does not start anew'
mutant probe $P 's/    if (pos < GXP_SKIP) return v;/    ;/' 'the pictures of the change count'
mutant probe $P 's/p->waited < GXP_PATIENCE/1/' 'a lost picture: the measuring never ends'
mutant probe $P 's/    if (p->on) return;/    ;/' 'a second touch starts it anew'
mutant pad $I 's/(-(float)x \/ g/((float)x \/ g/' 'tilt the wrong way round'
mutant pad $I 's/g > 256.0f \&\& g < 768.0f/1/' 'shaking counts as tilt'
mutant wpad $R 's/a\[2\] = s != 0 ? -s : 0;/a[2] = s != 0 ? s : 0;/' 'the remote tilts the wrong way round'
mutant wpad $R 's/r\[2\] != 0 ? -r\[2\] \/ g : 0.0f/r[2] != 0 ? r[2] \/ g : 0.0f/' 'the vertical of the game the wrong way round'
wait
cat $(ls $W/r* | sort -V); ! cat $W/r* | grep -q "MISSED\|FAIL"
