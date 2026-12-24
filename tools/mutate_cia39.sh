#!/bin/sh
# Faults put into copies of the CIA 39 changes (frames in parts, order of the GPU's commands, smaller texture levels, pictures taken
# once, reversed depth, log file); each must be caught by its test. JOBS=8 at a time (~20 s).
cd "$(dirname "$0")/.." || exit 1
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT; J=${JOBS:-8}
mkdir -p $W/base/3ds/launcher/source $W/base/tools
cp wii_*.c wii_*.h test_gx_order.c test_gx_stream.c test_gx_variant.c test_gx_zrange.c test_wii_gx_tex.c test_wii_gx_redo.c test_wii_gx_cache.c test_wii_logfile.c $W/base/
cp 3ds/launcher/source/*.h $W/base/3ds/launcher/source/; cp tools/log_unwrap.py $W/base/tools/
build() { case $1 in
  order) gcc -std=c11 -O2 -w -I3ds/launcher/source test_gx_order.c -lm -o t ;;
  stream) gcc -std=c11 -O2 -w -I3ds/launcher/source test_gx_stream.c -lm -o t ;;
  var) gcc -std=c11 -O1 -w -I3ds/launcher/source test_gx_variant.c -o t ;;
  zr) gcc -std=c11 -O1 -w -I3ds/launcher/source test_gx_zrange.c -lm -o t ;;
  tex) gcc -std=c11 -O2 -w -I. wii_gx.c test_wii_gx_tex.c -lm -o t ;;
  redo) gcc -std=gnu11 -O2 -w -I. wii_gx.c test_wii_gx_redo.c -lm -o t ;;
  cache) gcc -std=c11 -O2 -w -I. wii_gx.c test_wii_gx_cache.c -lm -o t ;;
  log) gcc -std=c11 -O2 -w -I. test_wii_logfile.c wii_logfile.c -lpthread -o t ;;
esac; }
n=0
one() { # suite file sed-expression what
  D=$W/m$n; cp -r $W/base $D; cd $D || exit 1; mkdir o
  if [ -n "$2" ]; then cp $2 save; sed -i "$3" $2; if cmp -s save $2; then echo "FAIL: mutant did not change anything: $4" >$W/r$n; return; fi; fi
  if ! build $1 2>err; then echo "FAIL: does not compile: $4 $(head -c 200 err)" >$W/r$n; return; fi
  if timeout 60 ./t o >out 2>&1; then r=passes; else r=caught; fi
  if [ -z "$2" ]; then [ $r = passes ] && echo "ok: $1 passes without a fault" >$W/r$n || echo "FAIL: $1 does not pass without a fault: $(tail -1 out)" >$W/r$n
  elif [ $r = caught ]; then echo "caught: $4" >$W/r$n; else echo "MISSED: $4" >$W/r$n; fi
}
mutant() { n=$((n + 1)); (one "$@") & [ $((n % J)) = 0 ] && wait; }
for s in order stream var zr tex redo cache log; do mutant $s "" "" ""; done
I=3ds/launcher/source; O=$I/gx_order.h; S=$I/gx_stream.h; V=$I/gx_variant.h; Z=$I/gx_zrange.h; G=wii_gx.c; L=wii_logfile.c
mutant order $O 's/case 0x110: if (g->dirty) gx_order_bad(g, GX_ORDER_TARGET);/case 0x110:/' 'cache emptied before the write-back not seen'
mutant order $O 's/if (g->dirty) { gx_order_bad(g, GX_ORDER_END); g->dirty = 0; }/;/' 'a list that ends before the write-back not seen'
mutant order $O 's/if (m \& v \& 0x10000u) g->ndrawn = 0;/g->ndrawn = 0;/' 'any texture setting counts as emptying the texture cache'
mutant order $O 's/if (m \& v \& 0x10000u) g->ndrawn = 0;/if (v \& 0x10000u) g->ndrawn = 0;/' 'the mask of the cache bit is ignored'
mutant order $O 's/if (a == col) { gx_order_bad(g, GX_ORDER_SELF); continue; }//' 'a draw that reads its own target not seen'
mutant stream $S 's/if (lists >= GX_SPLIT_MAX) return 0;//' 'more lists than the queue holds'
mutant stream $S 's/if (w <= 0 || left > w) return -1.0;/if (w <= 0) return -1.0;/' 'waits for a GPU that will not be ready in time'
mutant stream $S 's/const double room = GX_LATE_WAIT - late,/const double room = 25.0,/' 'waits whatever the clock says (CIA 38)'
mutant var $V 's/{"0s", 0, 1, 1, 1, /{"0s", 0, 1, 1, 0, /' 'the way 0s does not send the frame in parts'
mutant zr $Z 's/f >= 4 ? f ^ 2u : f/f/' 'depth reversed, the depth test not'
mutant zr $Z 's/if (mode \& GX_Z_REV) v = 16777215.0 - v;//' 'depth reversed, the clear value not'
mutant tex wii_gx.h 's/(clamped || !cutout)/1/' 'levels for cut-outs that repeat (the line in the sky)'
mutant tex wii_gx.h 's/return linear \&\& ztest \&\&/return linear \&\&/' 'levels for flat pictures (menus, text)'
mutant tex $G 's/        halve(p, \&iw, \&ih);  /        iw >>= 1; ih >>= 1;  /' 'a level that is a corner, not the mean'
mutant tex $G 's/w >> (n + 1) >= 8 \&\& h >> (n + 1) >= 8/w >> (n + 1) >= 4 \&\& h >> (n + 1) >= 4/' 'a level smaller than 8 x 8'
mutant tex $G 's/        e->hash = e->samp = 0, e->checked_frame = 0, e->gen_ok = 0;/        ;/' 'levels never made for a texture already there'
mutant redo $G 's/#define COPY_REGULAR 4u /#define COPY_REGULAR 400u /' 'a picture taken once taken for a regular one'
mutant redo $G 's/if (copy_is_new(dest) \&\& rec_again()) {/if (0) {/' 'left-out frame not drawn after all'
mutant redo $G 's/    if (!c.to_xfb \&\& G.frame_open \&\& !G.drawing \&\& copy_is_new(dest)) {/    if (0) {/' 'lost pictures not counted'
mutant redo $G 's/        G.tlut\[o->tmem\].data = o->data; G.tlut\[o->tmem\].len = o->len;/        G.tlut[o->tmem].data = NULL; G.tlut[o->tmem].len = 0;/' 'palettes of the left-out frame not put back'
mutant redo $G 's/^        run(g_rec.b, g_rec.len, 0, 0);$//' 'only the last buffer of the left-out frame runs again'
mutant log $L 's/p->pos = p->head; p->rounds++;/p->pos = 0; p->rounds++;/' 'the start of the run is overwritten'
mutant log $L 's/\*n = want < room ? want : room;/*n = want;/' 'the log file grows'
wait
cat $(ls $W/r* | sort -V); total=$(($(ls $W/r* | wc -l) - 8)); miss=$(cat $W/r* | grep -c '^MISSED\|^FAIL')
echo "$total faults, $miss not caught"; [ $miss = 0 ]
