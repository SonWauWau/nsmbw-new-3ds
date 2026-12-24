#!/bin/sh
# 3DS launcher checks that need no 390-file build (that is 3ds/launcher/build_3ds.sh):
#  1. wii_launcher.cpp, nsmbw_hle.cpp, wii_threads.cpp and 3ds/launcher/source/main.c compile with devkitARM
#     (-D__3DS__) and wii_launcher.o uses none of the host-only calls (signals, alarm, pthread, mmap, _exit);
#     main.c + launcher + runtime link against libctru with only the recompiled guest code missing.
#  2. every option in main.c's DEFAULT_ARGS is one wii_launcher_main parses, and the folders it names are the
#     ones make_sd.sh creates (mock source tree, nothing of wauwau's is read).
#  3. nsmbw.rsf asks for the 178 MB mode, an 8-byte-or-shorter title, a title id different from memtest's.
# Part 1 is skipped (not failed) without devkitARM.
cd "$(dirname "$0")" || exit 1
. ./devkit_env.sh >/dev/null 2>&1
fail=0; ok() { echo "ok: $1"; }; bad() { echo "FAIL: $1"; fail=1; }
T=$(mktemp -d)
if [ -x "$DEVKITARM/bin/arm-none-eabi-g++" ]; then
  P=$DEVKITARM/bin/arm-none-eabi-
  XENON=${XENONRECOMP_DIR:-$HOME/XenonRecomp}
  F="-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -D__3DS__ -DWII_PS_FAST_MADD -O2 -Wall -Wextra -Wno-unused-parameter -Wno-format -Wno-psabi -fno-strict-aliasing $(if [ -f ppc_opt/ppc_fast.h ]; then echo "-DWII_FLAT_RAM -DWII_CTX_REG -I ppc_opt"; else echo "-I ppc"; fi) -I . -I $XENON/XenonUtils -I $XENON/thirdparty/simde -I $DEVKITPRO/libctru/include"
  objs=""
  for f in wii_launcher nsmbw_hle wii_threads; do
    ${P}g++ -std=c++20 $F -c $f.cpp -o $T/$f.o 2>$T/err && [ ! -s $T/err ] && objs="$objs $T/$f.o" || { bad "$f.cpp for 3DS: $(head -c 400 $T/err)"; }
  done
  ${P}gcc -std=gnu11 $F -c 3ds/launcher/source/main.c -o $T/main.o 2>$T/err && [ ! -s $T/err ] && ok "3DS sources compile without warnings" || bad "main.c for 3DS: $(head -c 400 $T/err)"
  # GX backend: shader assembles, gx_citro.c compiles without warnings (its static asserts = wii_gx.h enums are libctru's)
  $DEVKITPRO/tools/bin/picasso -o $T/gx_xf.shbin 3ds/launcher/source/gx_xf.v.pica >$T/err 2>&1 && (cd $T && $DEVKITPRO/tools/bin/bin2s gx_xf.shbin > gx_xf_shbin.s) \
    && ${P}gcc -x assembler-with-cpp -c $T/gx_xf_shbin.s -o $T/gx_xf_shbin.o && ok "gx_xf.v.pica assembles" || bad "gx_xf.v.pica: $(head -c 400 $T/err)"
  ${P}gcc -std=gnu11 $F -c 3ds/launcher/source/gx_citro.c -o $T/gx_citro.o 2>$T/err && [ ! -s $T/err ] && ok "gx_citro.c compiles without warnings (enum asserts hold)" || bad "gx_citro.c for 3DS: $(head -c 600 $T/err)"
  ${P}gcc -std=gnu11 $F -c 3ds/launcher/source/gx_direct.c -o $T/gx_direct.o 2>$T/err && [ ! -s $T/err ] && ok "gx_direct.c compiles without warnings" || bad "gx_direct.c for 3DS: $(head -c 400 $T/err)"
  objs="$objs $T/gx_citro.o $T/gx_xf_shbin.o $T/gx_direct.o"
  ${P}gcc -std=gnu11 $F -c 3ds/launcher/source/snd_ndsp.c -o $T/snd_ndsp.o 2>$T/err && [ ! -s $T/err ] && ok "snd_ndsp.c compiles without warnings" || bad "snd_ndsp.c for 3DS: $(head -c 400 $T/err)"
  objs="$objs $T/snd_ndsp.o"
  grep -q "wii_irq_ai_want = wii_audio_want" 3ds/launcher/source/main.c && grep -q "else wii_ax_mix_on = 0" 3ds/launcher/source/main.c \
    && ok "sound on: AI interrupts follow the device; off: nothing is mixed" || bad "main.c does not wire the demand clock"
  sed -n '/^static void stop_and_wait/,/^}/p' 3ds/launcher/source/main.c | grep -q "snd_stop()" && ok "stop_and_wait ends the sound" || bad "stop_and_wait without snd_stop"
  host=$(${P}nm -u -C $T/wii_launcher.o 2>/dev/null | sed 's/^ *U //' | grep -E '^(sigaction|sigaltstack|alarm|pthread_[a-z_]*|mmap|madvise|_exit|strsignal)(\(.*\))?$' | tr '\n' ' ')
  [ -f $T/wii_launcher.o ] && [ -z "$host" ] && ok "3DS wii_launcher.o uses no host-only call" || bad "3DS wii_launcher.o calls host-only: $host"
  for f in wii_mem wii_funcs wii_ctxreg wii_hle wii_dol wii_boot wii_trace wii_hooks wii_ios wii_os_dump wii_irq wii_wpad wii_gxfifo wii_dsp wii_dvd wii_rel wii_rel_runtime wii_modules wii_isfs wii_memstat wii_input_script wii_ax wii_axfx wii_axthread wii_dvdthread wii_audio wii_fiber wii_prof wii_gx wii_gx_batch wii_xf_layout wii_xf_fold wii_gxthread wii_sampler wii_logfile; do
    ${P}gcc -std=gnu11 $F -c $f.c -o $T/$f.o || bad "$f.c for 3DS"; objs="$objs $T/$f.o"
  done
  # link without the generated code: the only undefined symbols may be the recompiled functions + the mapping table
  ${P}g++ -specs=3dsx.specs -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft $objs $T/main.o -L $DEVKITPRO/libctru/lib -lcitro3d -lctru -lm -o $T/x.elf 2>$T/link
  und=$(grep -o "undefined reference to \`[^']*'" $T/link | sed "s/.*\`//; s/'//" | sort -u | grep -vE '^(sub_[0-9A-F]{8}|__imp__sub_[0-9A-F]{8}|_xstart(\(.*\))?|PPCFuncMappings)$' | tr '\n' ' ')
  [ -z "$und" ] && ok "3DS link: only guest code missing ($(grep -o "undefined reference to \`[^']*'" $T/link | sort -u | wc -l) recompiled symbols)" || bad "3DS link: unexpected undefined symbols: $und"
  grep -q "svc.*0x28\|svcGetSystemTick" 3ds/launcher/source/main.c && ok "main.c times with the system tick" || bad "main.c timing"
  # first New 2DS XL run: libctru's __system_allocateHeaps svcBreak'd on a failed heap allocation before main.
  # main.c defines its own (strong) one that never calls svcBreak and records the numbers instead.
  ${P}nm $T/main.o | grep -q " T __system_allocateHeaps$" && ok "main.c overrides __system_allocateHeaps" || bad "main.c does not define __system_allocateHeaps"
  ${P}objdump -dr $T/main.o | sed -n '/<__system_allocateHeaps>:/,/^$/p' | grep -q "svcBreak" && bad "own __system_allocateHeaps calls svcBreak" || ok "own __system_allocateHeaps never calls svcBreak"
  # clean quit (CIA 25; the first quit on the New 2DS XL crashed): GX thread stopped, citro3d + gfx shut, then exit
  q=$(sed -n '/^static void stop_and_wait/,/^}/p' 3ds/launcher/source/main.c | grep -o "wii_gxthread_stop()\|gx_citro_exit()\|gfxExit()\|exit(code)" | tr '\n' ' ')
  [ "$q" = "wii_gxthread_stop() gx_citro_exit() gfxExit() exit(code) " ] && ok "stop_and_wait: GX thread stop, C3D_Fini, gfxExit, then exit" || bad "stop_and_wait shutdown order: '$q'"
  sed -n '/^void gx_citro_exit/,/^}/p' 3ds/launcher/source/gx_citro.c | grep -q "C3D_Fini" && ok "gx_citro_exit calls C3D_Fini" || bad "gx_citro_exit without C3D_Fini"
  # FPS counter (CIA 24): own 2-row console window above the log window, fed by the top-screen present count
  grep -q "consoleSetWindow(&g_fps_con, 0, 0, 40, 2)" 3ds/launcher/source/main.c && grep -q "consoleSetWindow(&g_log_con, 0, 2, 40, 28)" 3ds/launcher/source/main.c \
    && ok "FPS window rows 0-1, log window rows 2-29 (no overlap)" || bad "FPS / log console windows changed or overlap"
  sed -n '/if (c->to_xfb) {/,/C3D_FrameEnd/p' 3ds/launcher/source/gx_citro.c | grep -q "gx_citro_frames_shown++" \
    && ok "FPS counts the presents of drawn frames" || bad "gx_citro_frames_shown not counted where frames are presented"
  ${P}nm $T/main.o | grep -q " U gx_citro_frames_shown" && ok "main.c reads gx_citro_frames_shown" || bad "main.c does not use gx_citro_frames_shown"
  # hardware heap limit (2026-12-14): the big runtime buffers go to the linear heap
  grep -q "wii_modules_alloc = linearAlloc" 3ds/launcher/source/main.c && grep -q "wii_gxthread_alloc = linearAlloc" 3ds/launcher/source/main.c \
    && ok "module buffers + GX ring in the linear heap" || bad "module / GX ring buffers not moved to the linear heap"
  # guest sampler on core 1 (CIA 26)
  grep -q "threadCreate(sampler_main" 3ds/launcher/source/main.c && ${P}nm $T/main.o | grep -q " U wii_sampler_take" \
    && ok "guest sampler thread calls wii_sampler_take" || bad "guest sampler thread missing"
  if [ -f build/3ds/nsmbw.elf ]; then
    ${P}objdump -d build/3ds/nsmbw.elf | sed -n '/<__system_allocateHeaps>:/,/^$/p' | grep -q "svcBreak" && bad "build/3ds/nsmbw.elf: __system_allocateHeaps still calls svcBreak (libctru's?)" || ok "build/3ds/nsmbw.elf uses the own heap setup"
    # a system call that is not in the CIA's list ends the program on a 3DS (not in Azahar)
    sed -n '/SystemCallAccess/,/^ *[A-Za-z]*: *$/p' 3ds/launcher/nsmbw.rsf | grep -oE '[0-9]+ *$' | tr -d ' ' | sort -u > $T/allowed
    ${P}objdump -d build/3ds/nsmbw.elf | grep -oE '[[:space:]]svc[[:space:]]+0x[0-9a-f]+' | awk '{print $2}' | while read x; do echo $((x)); done | sort -u > $T/used
    [ $(wc -l < $T/used) -gt 20 ] && [ -z "$(comm -13 $T/allowed $T/used)" ] && ok "all $(wc -l < $T/used) system calls of the program are allowed in nsmbw.rsf" || bad "system calls not in nsmbw.rsf: $(comm -13 $T/allowed $T/used | tr '\n' ' ')"
  fi
else
  echo "SKIPPED (part 1): devkitARM not installed"
fi
# 2. DEFAULT_ARGS vs the launcher's option parser and make_sd.sh's folders
args=$(sed -n '/DEFAULT_ARGS =/,/;/p' 3ds/launcher/source/main.c | grep -o '"[^"]*"' | tr -d '"' | tr '\n' ' ')
[ -n "$args" ] && ok "DEFAULT_ARGS found: $args" || bad "DEFAULT_ARGS not found in main.c"
for o in $(echo "$args" | tr ' ' '\n' | grep '^--'); do
  grep -q "a == \"$o\"" wii_launcher.cpp || bad "DEFAULT_ARGS option $o is not parsed by wii_launcher.cpp"
done
mkdir -p $T/src/private_disc/sys $T/src/private_rels $T/src/private_nand/shared2/sys $T/src/private_saves/title $T/sd/nsmbw/disc/old
echo dol > $T/src/main.dol; echo fst > $T/src/private_disc/sys/fst.bin; echo m > $T/src/private_rels/modules.toml
echo s > $T/src/private_nand/shared2/sys/SYSCONF; echo keep > $T/sd/nsmbw/args.txt
SRC=$T/src sh 3ds/launcher/make_sd.sh $T/sd >/dev/null || bad "make_sd.sh failed on the mock tree"
[ -f $T/sd/nsmbw/main.dol ] && [ -f $T/sd/nsmbw/disc/sys/fst.bin ] && [ -f $T/sd/nsmbw/rels/modules.toml ] && \
  [ -f $T/sd/nsmbw/nand/shared2/sys/SYSCONF ] && [ -d $T/sd/nsmbw/saves/title ] && ok "make_sd.sh layout" || bad "make_sd.sh layout"
[ ! -d $T/sd/nsmbw/disc/old ] && [ "$(cat $T/sd/nsmbw/args.txt)" = keep ] && ok "make_sd.sh replaces disc/, keeps args.txt" || bad "make_sd.sh stale files / args.txt"
for d in main.dol "--disc disc" "--rels rels" "--nand nand" "--saves saves"; do
  echo "$args" | grep -q -- "$d" || bad "DEFAULT_ARGS lacks \"$d\" (make_sd.sh layout)"
done
rm -rf $T/sd2; mkdir $T/sd2; rm $T/src/private_rels/modules.toml
SRC=$T/src sh 3ds/launcher/make_sd.sh $T/sd2 >/dev/null && bad "make_sd.sh accepted a tree without modules.toml" || ok "make_sd.sh refuses an incomplete source"
[ ! -e $T/sd2/nsmbw ] && ok "nothing written on refusal" || bad "make_sd.sh wrote before refusing"
# 3. rsf
R=3ds/launcher/nsmbw.rsf
grep -q "SystemModeExt *: 178MB" $R && ok "rsf: 178 MB mode" || bad "rsf: SystemModeExt not 178MB"
t=$(awk -F'"' '/^  Title /{print $2}' $R); [ -n "$t" ] && [ ${#t} -le 8 ] && ok "rsf title '$t' (<= 8 chars)" || bad "rsf title '$t'"
u1=$(awk '/UniqueId/{print $3}' $R); u2=$(awk '/UniqueId/{print $3}' 3ds/memtest/memtest.rsf)
[ "$u1" != "$u2" ] && ok "rsf UniqueId $u1 differs from memtest $u2" || bad "rsf UniqueId same as memtest"
grep -qE "^  EnableCompress *: false" $R && ok "rsf: .code stored uncompressed (39 MB > 24-bit LZ length)" || bad "rsf: EnableCompress is not false"
# 4. tools/cia_code.py: memtest.cia (ran in Azahar) decodes to its ELF; one flipped .code byte and the first
#    nsmbw.cia (16.1 MB compressed, crashed at 0x00100000 in Azahar) are refused
if [ -f 3ds/memtest/memtest.cia ] && [ -f 3ds/memtest/memtest.elf ]; then
  python3 tools/cia_code.py 3ds/memtest/memtest.cia 3ds/memtest/memtest.elf >/dev/null && ok "cia_code: memtest.cia .code == ELF" || bad "cia_code rejects the good memtest.cia"
  python3 - 3ds/memtest/memtest.cia $T/flip.cia <<'PY'
import sys; sys.path.insert(0, 'tools'); import cia_code
d = bytearray(open(sys.argv[1], 'rb').read()); _c, _s, code = cia_code.cia_code(sys.argv[1])
i = bytes(d).find(code); d[i + 100] ^= 0x01; open(sys.argv[2], 'wb').write(d)
PY
  python3 tools/cia_code.py $T/flip.cia 3ds/memtest/memtest.elf >/dev/null && bad "cia_code accepted a flipped .code byte" || ok "cia_code catches one flipped .code byte"
else
  echo "SKIPPED (cia_code): no memtest.cia (memtest build suite)"
fi
if [ -f build/3ds/nsmbw.cia.bad_compress ]; then
  python3 tools/cia_code.py build/3ds/nsmbw.cia.bad_compress build/3ds/nsmbw.elf | grep -q "24-bit LZ footer" && ok "cia_code refuses the first (Azahar-crashing) nsmbw.cia" || bad "cia_code accepted the overflowed nsmbw.cia"
fi
# 5. tools/heap_split.py: the model reproduces both Azahar measurements (memtest178: heap 126.7 MB; the 2nd nsmbw.cia:
#    automatic heap 0x07FEE000 = R3 at libctru's panic), and flags heap-into-stack and a too small linear heap
python3 - <<'PY' || fail=1
import sys; sys.path.insert(0, 'tools'); import heap_split as h
bad = 0
def chk(c, m):
    global bad
    print(('ok: ' if c else 'FAIL: ') + m); bad += not c
r = h.split(178 << 20, 0x2470, 0x6e, 0xc6, 0x2d154, 0x40000, 0, 12 << 20)
chk(r[0] == 0x07FEE000 and r[4] and 'inside the initial stack' in r[4][0], 'heap_split: 2nd nsmbw.cia (auto heap) = 0x07FEE000 as in Azahar, flagged')
r = h.split(178 << 20, 0x18, 2, 2, 0x26ea070, 0x40000, 0, 12 << 20)
chk(abs(r[0] / 1048576 - 126.7) < 0.05 and not any('initial stack' in p for p in r[4]), 'heap_split: memtest178 heap 126.7 MB as in Azahar, below the stack')
r = h.split(178 << 20, 0x2470, 0x6e, 0xc6, 0x2d154, 0x40000, 96 << 20, 0)
chk(not r[4] and r[1] >= h.LINEAR_MIN, f'heap_split: fixed 96 MB heap fits, linear {r[1] / 1048576:.2f} MB')
r = h.split(178 << 20, 0x2470, 0x6e, 0xc6, 0x2d154, 0x40000, 118 << 20, 0)
chk(any('past 0x0E000000' in p for p in r[4]), 'heap_split: 118 MB heap flagged (real hardware stops at 0x0E000000)')
r = h.split(178 << 20, 0x2470, 0x6e, 0xc6, 0x2d154, 0x40000, 0x07FC1000, 0)
chk(any('initial stack' in p for p in r[4]), 'heap_split: one page into the stack flagged')
r = h.split(178 << 20, 0x2470 + 0x1000, 0x6e, 0xc6, 0x2d154, 0x40000, 96 << 20, 0)
chk(any('linear heap' in p for p in r[4]), 'heap_split: 16 MB more code -> linear < 30 MB flagged')
sys.exit(1 if bad else 0)
PY
grep -q "^u32 __ctru_heap_size = 96 \* 1024 \* 1024;" 3ds/launcher/source/main.c && grep -q "^u32 __ctru_linear_heap_size = 0;" 3ds/launcher/source/main.c \
  && ok "main.c fixes the heap (96 MB, hardware limit) and gives the linear heap the rest" || bad "main.c heap split changed (check tools/heap_split.py on the build)"
# CIA 31 in Azahar (2026-12-20): 1-1 grey, the level's full-screen EFB copies found no VRAM and sampled white (gx_copysize.h)
gcc -std=c11 -Wall -Wextra -I 3ds/launcher/source test_gx_copysize.c -o $T/tcs 2>$T/err && [ ! -s $T/err ] && $T/tcs >$T/tcs.out \
  && ok "gx_copysize.h: $(tail -1 $T/tcs.out)" || bad "gx_copysize.h test: $(cat $T/err $T/tcs.out 2>/dev/null | head -c 600)"
grep -q 'gx_copy_dims(gt->w, gt->h, gx_citro_opt_copysmall, &rw, &rh);' 3ds/launcher/source/gx_citro.c \
  && grep -q 'C3D_TexInitVRAM(&t->tex, (u16)rw, (u16)rh, GPU_RGBA8)' 3ds/launcher/source/gx_citro.c \
  && ok "EFB copy targets get their size from gx_copysize.h" || bad "copy_to_tex does not use gx_copy_dims"
grep -q 't && t->copy_lost ? &C.nothing : &C.dummy' 3ds/launcher/source/gx_citro.c \
  && ok "a copy without VRAM samples as transparent black, not white" || bad "a lost EFB copy would paint white over the picture"
# hardware run 5 (2026-12-14): GPU-transform draws at clip z = 0 invisible on the 2DS -> depth pulled inside (gx_zrange.h)
gcc -std=c11 -Wall -Wextra -I 3ds/launcher/source test_gx_zrange.c -o $T/tz -lm 2>$T/err && [ ! -s $T/err ] && $T/tz >$T/tz.out \
  && ok "gx_zrange.h: $(tail -1 $T/tz.out)" || bad "gx_zrange.h test: $(cat $T/err $T/tz.out 2>/dev/null | head -c 600)"
G=3ds/launcher/source/gx_citro.c; M=3ds/launcher/source/main.c
sed -n '/^int gx_citro_screen/,/^}/p' $G | grep -B1 'C.top = C3D_RenderTargetCreate' | grep -q 'gx_citro_opt_wide == 1 && snd_emulator()' && ok "400 columns in an emulator (it shows half of 800)" || bad "800 columns in an emulator"
# draws written without citro3d (gx_direct.c, 2026-12-22): citro3d must get its state back before it does anything else
sed -n '/^static void pass_mode/,/^}/p' $G | grep -q 'direct_leave();' && ok "pass_mode hands the GPU state back to citro3d" || bad "pass_mode without direct_leave"
sed -n '/^static int be_frame_begin/,/^}/p' $G | grep -q 'C.xf_mode = 1; pass_mode();' && ok "a new frame starts with citro3d" || bad "be_frame_begin keeps the direct mode"
sed -n '/^static void be_xf_draw/,/^}/p' $G | grep -B2 -E '(^|[ {])return; *}?$' | grep -q 'pend_rows(x);' && [ "$(sed -n '/^static void be_xf_draw/,/^}/p' $G | grep -cE 'return;')" = "$(sed -n '/^static void be_xf_draw/,/^}/p' $G | grep -c 'pend_rows(x);')" ] && ok "a dropped xf draw still takes its matrix rows" || bad "a dropped xf draw loses matrix rows"
grep -q 'C.efb_mtx.r\[2\].z = gx_z_scale(zmode())' $G && grep -q 'C.efb_mtx.r\[2\].w = gx_z_off(zmode())' $G \
  && ok "EFB matrix (GPU + CPU transform) pulls depth inside" || bad "efb_matrix without gx_zrange.h"
grep -q 'gx_zmap(-(float)c->clear_zval' $G && grep -q 'gx_zmap_raw24(C.clear_z, zmode())' $G \
  && ok "clear quad + depth memory fill use the same depth mapping" || bad "clear paths not mapped like the draws"
[ "$(grep -cE 'efb_quad\(dx0, -?dy0, dx1, -?dy1, -0\.5f,' $G)" = 2 ] && [ "$(grep -c '^ .*efb_quad(' $G)" = 3 ] \
  && ok "EFB copy quads not at z = 0" || bad "an EFB copy quad still at z = 0 (dropped on hardware)"
awk '/^static void heartbeat/,/^}/' $M | awk '/variant_test\(count\);/{v=NR} /if \(beat\) \{/{if(!b)b=NR} END{exit !(v && b && v < b)}' \
  && ok "variant test runs every retrace (before the 60-retrace block)" || bad "variant_test not called every retrace"
V=3ds/launcher/source/gx_variant.h
gcc -std=c11 -Wall -Wextra -I 3ds/launcher/source test_gx_variant.c -o $T/tv 2>$T/err && [ ! -s $T/err ] && $T/tv >$T/tv.out \
  && ok "$(tail -1 $T/tv.out)" || bad "gx_variant.h test: $(cat $T/err $T/tv.out 2>/dev/null | head -c 600)"
# hardware run 7 (2026-12-22): a stopped GPU must be noticed before the test gives a way up as "not drawn" (60 retraces/s)
late=$(sed -n 's/^#define GXV_LATE \([0-9]*\)u.*/\1/p' $V); set=$(sed -n 's/^#define GXV_SETTLE \([0-9]*\)u.*/\1/p' $V); st=$(sed -n 's/^#define GPU_STUCK_MS \([0-9]*\)\.0.*/\1/p' $G)
[ $(( (late + set) * 1000 / 60 )) -ge $((st + 500)) ] && grep -q '^#define GXV_LAST 290u' $V && ok "GPU stop noticed (${st} ms) inside a test window, test over before the scripted A press (300)" || bad "GXV_SETTLE + GXV_LATE against GPU_STUCK_MS"
r1=$(grep -n 'variant_read_log();$' $M | tail -1 | cut -d: -f1); r2=$(grep -n '^    if (log_open()) {' $M | cut -d: -f1); r3=$(grep -n '^    variant_start();' $M | cut -d: -f1); r4=$(grep -n 'wii_launcher_main(argc, argv);' $M | cut -d: -f1)
[ -n "$r1" ] && [ "$r1" -lt "$r2" ] && [ "$r2" -lt "$r3" ] && [ "$r3" -lt "$r4" ] && ok "the last log is read before it is overwritten, the ways left out are written into the new one" || bad "variant_read_log / variant_start order"
awk '/^static void variant_test/,/^}/' $M | awk '/GXTEST try/{t=NR} /log_sync\(\);/{if(t&&!f)f=NR} END{exit !(t && f && f <= t+2)}' && ok "a try is on the SD card before the GPU gets it" || bad "GXTEST try not flushed"
awk '/^void gx_citro_exit/,/^}/' $G | awk '/if \(g_gpu_stuck\)/{s=NR} /C3D_Fini/{f=NR} END{exit !(s && f && s < f)}' && ok "quitting does not wait for a stopped GPU" || bad "gx_citro_exit waits for a stopped GPU"
sed -n '/^static void be_xf_draw/,/^}/p' $G | grep -q 'if (!gx_citro_opt_direct) direct_leave();' && ok "direct writing can be switched off in the run" || bad "be_xf_draw keeps the direct mode"
# hardware run 6 (2026-12-14): per-frame flush of only what the GPU reads; CPU mode measured, not assumed
awk '/^static void frame_end/,/^}/' $G > $T/fe.c
grep -q 'C3D_FrameEnd(GX_CMDLIST_FLUSH)' $T/fe.c && grep -q 'GSPGPU_FlushDataCache(C.batch.vbo, vb)' $T/fe.c && grep -q 'GSPGPU_FlushDataCache(C.batch.ibo, ib)' $T/fe.c \
  && [ "$(grep -c 'C3D_FrameEnd(0);' $G)" = 2 ] && grep -q 'if (gx_citro_opt_fullflush) C3D_FrameEnd(0);' $G \
  && ok "frame end flushes the frame's VBO + index ranges, not the whole linear heap (C3D_FrameEnd(0) only for --gx-full-flush / exit)" \
  || bad "frame_end: whole-heap flush back, or a range missing"
awk '/^static void be_tex_upload/,/^}/' $G | grep -q 'C3D_TexFlush(&t->tex)' && ok "CPU-written textures flushed at upload" || bad "be_tex_upload without C3D_TexFlush"
grep -q '^   - dsp::DSP$' $R && grep -q '^   - 1ff00000-1ff7ffff$' $R && ok "rsf: DSP service and DSP memory (sound)" || bad "rsf without dsp::DSP or the DSP memory range"
grep -q '^   - ptm:sysm$' 3ds/launcher/nsmbw.rsf && ok "rsf: ptm:sysm (CPU mode switch)" || bad "rsf without ptm:sysm"
! grep -q 'osSetSpeedupEnable' $M && awk '/^static void heartbeat/,/^}/' $M | grep -q 'cpu_test(count, now);' \
  && ok "CPU mode: measured on the map (cpu_test every retrace), never forced" || bad "CPU mode forced or cpu_test not called"
# hardware run 8 (2026-12-22): log.txt stood in the game's way for 4 - 7 s whenever it grew into a new cluster of the card
awk '/^static int log_open/,/^}/' $M | grep -q 'wii_logfile_open("log.txt", LOG_BYTES, LOG_HEAD, LOG_RING)' && awk '/^static void log_sync/' $M | grep -q 'wii_logfile_sync(' \
  && awk '/^static void stop_and_wait/,/^}/' $M | grep -q 'wii_logfile_close();' && [ "$(grep -c 'fopen("log.txt"' $M)" = 1 ] \
  && ok "log.txt has a fixed size and a thread of its own" || bad "log.txt is written by the game's thread again"
R=3ds/launcher/source/report.h
awk '/^static void report\(/,/^}/' $R | grep -q 'cpu_watch(count, big);' && awk '/^static void cpu_watch/,/^}/' $M | grep -q 'cpu_set(g_cpu_pick)' \
  && ok "CPU mode: set again when Rosalina's menu has switched it off" || bad "cpu_watch missing"
grep -q 'wii_gx_must_draw ? GX_MUST_WAIT' $G && grep -q '!wii_gx_must_draw && n++' $G && ok "a frame with a picture taken once is waited for" || bad "wii_gx_must_draw not honoured"
# frames sent in parts (CIA 39): citro3d must know that something was drawn, or it changes the render target / ends the list without
# writing the framebuffer cache back (only the 2DS shows it; gx_order.h finds it: 1276 faults without this line, 0 with it)
sed -n '/^static void direct_draw/,/^}/p' $G | tail -3 | grep -q 'if (S.ok) CTX_FLAGS |= 2u;' && ok "a direct draw tells citro3d that something was drawn" || bad "direct_draw without citro3d's drawn flag"
sed -n '/^static void stream_begin/,/^}/p' $G | grep -q 'if (first) { first = 0; stream_init(); }' && [ "$(grep -c 'stream_init();' $G)" = 1 ] \
  && ok "frames in parts: set up at the first frame (libctru has the command buffer only then)" || bad "stream_init not at the first frame (never active)"
sed -n '/^static void stream_end/,/^}/p' $G | grep -q 'if (gx_citro_opt_order_check) order_check();' && ! grep -q 'opt_direct_check) order_check' $G \
  && ok "order check with its own option (citro3d, asked for each draw too, would set the flag itself)" || bad "order check hidden by --gx-direct-check"
grep -q 't->tex.maxLevel = s->tex\[u\].small ? (u8)t->levels : 0;' $G && ok "smaller texture levels only where wii_gx.c allows them" || bad "unit_tex: levels read for every draw"
# CIA 31 (from hardware run 6): no new SD files during the run, bounded GPU wait, live buttons
awk '/^static void probe_save/,/^}/' $G | sed -n 3p | grep -q 'if (!gx_citro_opt_probe_save) return;' && grep -q '^int gx_citro_opt_probe_save = 0;' $G \
  && ok "probe dumps only with --gx-probe-save (each new file froze the 2DS ~14 s)" || bad "probes write files by default"
! grep -q 'fflush(stdout)' $G && ok "the GX thread never writes the SD log" || bad "gx_citro.c flushes the log on the GX thread"
[ "$(grep -c 'C3D_FrameBegin(' $G)" = 2 ] && [ "$(grep -c 'C3D_FrameBegin(C3D_FRAME_NONBLOCK)' $G)" = 2 ] && [ "$(awk '/^static int gpu_begin/,/^}/' $G | grep -c 'c3d_begin()')" = 2 ] && awk '/^static int be_frame_begin/,/^}/' $G | grep -q 'if (!gpu_begin())' \
  && awk '/^static int gpu_begin/,/^}/' $G | grep -q 'if (ok || w >= cap) break;' && ok "frame begin waits a bounded time for the GPU" || bad "be_frame_begin does not go through gpu_begin"
awk '/^static void heartbeat/,/^}/' $M > $T/hb.c
grep -q 'wii_input_live_enable(1)' $T/hb.c && grep -q 'if (!live_on && (!variant_on() || g_gxv.state == GXV_DONE))' $T/hb.c && grep -q 'if (g_pad_quit) wii_launcher_stop(17' $T/hb.c && [ "$(grep -c 'hidScanInput()' $M)" = 2 ] \
  && ok "buttons: live after the strap test, START+SELECT stops, one scanner at a time" || bad "button wiring changed"
# micro stutters (CIA 43): the game's thread formats, compares and reads back nothing in the middle of a level
! grep -q 'bottom_check\|cpu_watch\|wii_gxthread_sync\|memcmp' $T/hb.c && [ "$(grep -c 'fps_update\|present()\|fflush' $T/hb.c)" = 1 ] && grep 'fps_update' $T/hb.c | grep -q 'else { report(&g_ask);' \
  && ok "reports, FPS line and console: not on the game's thread (only when no thread could be made)" || bad "heartbeat does the reports itself again"
grep -A2 'the top screen read back' $T/hb.c | grep -q 'if (gx_citro_opt_probe_save && ' && ok "the top screen is read back only with --gx-probe-save" || bad "screen read-back in normal play"
grep -q 'threadCreate(report_main, NULL, 32 \* 1024, 0x3B, cores\[i\], true)' $R && grep -q 'cores\[\] = { 1, 2 }' $R && ok "report thread: lowest priority, core 1" || bad "report thread changed"
P5=$(awk '/^static void pace_init/,/^}/' $G); echo "$P5" | grep -q 'S.pace = all;' && ! awk '/^static void stream_init/,/^}/' $G | grep -q pace_init && grep -q 'if (!tried && gx_citro_opt_pace) { tried = 1; pace_init(); }' $G \
  && ok "picture timing starts with the first frame in parts, not at start-up (there the parts are still off)" || bad "pace_init: called too early, never switched on"
# function order (tools/func_order.sh): the ordered ones stand together at the front, behind the start-up code; nothing is lost
OB=3ds/launcher/build_3ds.sh
grep -q 'KEEP(\*(.crt0)) KEEP(\*(.init))' $OB && grep -q '\[ "$e" = 00100000 \]' $OB && ok "build: start-up code in front of the ordered functions, _start checked" || bad "function order can move _start (the CIA then never starts)"
if [ -f build/3ds/nsmbw.elf ] && [ -f 3ds/launcher/func_order.txt ]; then
  ${P}nm -n build/3ds/nsmbw.elf > $T/nm.txt
  grep -q '^00100000 T _start$' $T/nm.txt && ok "_start at 0x100000" || bad "_start is not at 0x100000"
  sed -nE 's/^.* (__imp__|fast_)sub_([0-9A-F]{8})$/\2/p' $T/nm.txt | uniq | head -"$(grep -c '^[0-9A-F]' 3ds/launcher/func_order.txt)" > $T/o1; grep '^[0-9A-F]' 3ds/launcher/func_order.txt > $T/o2
  cmp -s $T/o1 $T/o2 && ok "the ordered functions come first, as listed ($(wc -l < $T/o2))" || bad "function order not in the program (built with another list?)"
fi
t0=$(sed -n 's/^#define CPU_T0 \([0-9]*\)u.*/\1/p' $M); sl=$(sed -n 's/^#define CPU_SLICE \([0-9]*\)u.*/\1/p' $M); ro=$(sed -n 's/^#define CPU_ROUNDS \([0-9]*\)u.*/\1/p' $M)
[ "$t0" -ge 630 ] && [ $((t0 + 4 * sl * ro)) -le 900 ] && ok "CPU mode test inside the title screen ($t0..$((t0 + 4 * sl * ro)))" || bad "CPU mode test leaves the title screen (626..916)"
rm -rf $T
[ $fail = 0 ] && echo "3DS launcher checks passed" || { echo "3DS launcher checks FAILED"; exit 1; }
