#!/bin/sh
# Mutation check of the CIA 37 changes: one deliberate bug each in a copy of the source, the named test must FAIL on every one.
# Mutants run side by side (JOBS, default 6). Not part of run_all_tests.sh.   sh tools/mutate_cia37.sh
cd "$(dirname "$0")/.." || exit 1
T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT
R=$PWD; n=0; : > "$T/list"
mutant() { n=$((n + 1)); printf '%s\t%s\t%s\t%s\n' "$1" "$2" "$3" "$4" > "$T/m$n"; echo "$n" >> "$T/list"; }   # test file sed name
cat > "$T/one.sh" <<'S'
#!/bin/sh
IFS='	' read -r t f s name < "$T/m$1"
D=$T/d$1; mkdir -p "$D/3ds/launcher/source"
cp "$R"/*.c "$R"/*.h "$D"/; cp "$R"/3ds/launcher/source/gx_direct.* "$R"/3ds/launcher/source/gx_z*.h "$D/3ds/launcher/source"/ 2>/dev/null
cd "$D" || exit 1
before=$(md5sum "$f"); sed -i "$s" "$f"
[ "$before" = "$(md5sum "$f")" ] && { echo "ANCHOR MISSING: $name"; exit 0; }
case $t in
state)  gcc -std=c11 -O2 -w -I. wii_gx.c test_wii_gx_state.c -lm -o t ;;
cache)  gcc -std=c11 -O2 -w -I. wii_gx.c test_wii_gx_cache.c -lm -o t ;;
direct) gcc -std=gnu11 -O2 -w -I. -I3ds/launcher/source test_gx_direct.c 3ds/launcher/source/gx_direct.c wii_gx.c wii_xf_layout.c -lm -o t ;;
irq)    gcc -std=c11 -O2 -w -I. wii_irq.c test_wii_irq.c -o t ;;
thread) gcc -std=c11 -O2 -w -I. -pthread wii_gxthread.c test_wii_gxthread.c -o t ;;
esac 2> err || { echo "BUILD FAILED: $name: $(head -3 err)"; exit 0; }
if timeout 100 ./t > out 2>&1; then echo "MISSED: $name"; else echo "caught: $name (exit $?, $(grep -m1 FAIL out | cut -c1-90))"; fi
rm -rf "$D"
S
mutant state  wii_gx.c 's#wii_words_same(k->ksel, bp + 0xF6, 8) \&\& ##' 'TEV cache: konst selection not compared, hash neither;'
mutant state  wii_gx.c 's#wii_words_same(k->kregs, G.kregs, 8) \&\&##;s#h = wii_words_hash(h, G.kregs, 8); ##' 'TEV cache ignores the konst colors'
mutant state  wii_gx.c 's#h = wii_words_hash(h, bp + 0x28, 8); ##;s#wii_words_same(k->order, bp + 0x28, 8) \&\& ##' 'TEV cache ignores the texture order'
mutant state  wii_gx.c 's#h = wii_words_hash(h, bp + 0xC0, 40)#h = wii_words_hash(h, bp + 0xC0, 32)#;s#wii_words_same(k->env, bp + 0xC0, 40)#wii_words_same(k->env, bp + 0xC0, 32)#' 'TEV cache ignores the last 8 stage registers'
mutant state  wii_gx.c 's#if (a >= 0x101A \&\& a <= 0x1026) g_view_gen++;#;#' 'projection change not noticed'
mutant state  wii_gx.c 's#g_vgen++; g_view_gen++; }#g_vgen++; }#' 'EFB rectangle change not noticed by the clip constants'
mutant state  wii_gx.c 's#        if (diff)                                /\*#        if (0) /*#' 'matrix change not marked for the GPU'
mutant state  wii_gx.c 's#r <= (addr + cnt - 1) >> 2; r++) g_xf_dirty#r < (addr + cnt - 1) >> 2; r++) g_xf_dirty#' 'last matrix row not marked for the GPU'
mutant cache  wii_gx.c 's#G.efb_filter\[efb_bit(G.efb\[k\].addr) >> 5\] |= #G.efb_filter[0] \&= #' 'EFB filter never filled'
mutant direct 3ds/launcher/source/gx_direct.c 's#if (all || !same(key, d->lay_key, GXD_LAY_KEY)) {#if (all) {#' 'layout change not sent'
mutant direct 3ds/launcher/source/gx_direct.c 's#wii_vec4_diff(d->blk, b, i, GXD_BLOCK)) < GXD_BLOCK;#wii_vec4_diff(d->blk, b, i, GXD_BLOCK - 1)) < GXD_BLOCK - 1;#' 'last uniform of the block not compared'
mutant direct 3ds/launcher/source/gx_direct.c 's#if (all || !wii_words_same(d->view_clip, x->view_clip, 16) || #if (all || #' 'view change not sent'
mutant irq    wii_irq.c 's#if (wii_irq_vi_hold \&\& vi_wait < 1000000u)#if (0)#' 'retrace not held back'
mutant thread wii_gxthread.c 's#(int32_t)(T.rd - mark) >= 0#(int32_t)(T.rd - mark) >= -64#' 'mark reached 64 bytes early'
mutant thread wii_gxthread.c 's#if (!ns) r = 0;#if (!ns) r = 1;#' 'a look says done although it is not'
mutant thread wii_gxthread.c 's#{ r = REACHED; break; }#{ r = 1; break; }#' 'time over taken as done'
export T R
xargs -P "${JOBS:-6}" -n 1 sh "$T/one.sh" < "$T/list" | tee "$T/res"
c=$(grep -c '^caught' "$T/res"); echo "$c of $n caught"; [ "$c" -eq "$n" ]
