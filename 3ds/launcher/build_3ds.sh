#!/bin/sh
# Builds the 3DS launcher CIA (New 3DS, 178 MB mode) from ppc/ + the runtime + 3ds/launcher/source/main.c.
#   3ds/launcher/build_3ds.sh          -> build/3ds/nsmbw.elf, build/3ds/nsmbw.cia
#   FULL=1 3ds/launcher/build_3ds.sh   also build/3ds/nsmbw_full.cia with the game's files inside (inside.h; own title id, own icon name)
#   OPT=-Os 3ds/launcher/build_3ds.sh  (default -O2; objects go to build/3ds/<OPT>/, so switching is cheap)
# Needs devkitARM (. ./devkit_env.sh), makerom ($MAKEROM), ~/XenonRecomp with WII-PATCH 4h (fix_rdtsc_arm.py).
# The CIA contains code translated from wauwau's main.dol: private, never share it. Game files stay on the SD card.
cd "$(dirname "$0")/../.." || exit 1
. ./devkit_env.sh
XENON=${XENON:-$HOME/XenonRecomp}
OPT=${OPT:--O2}
# only for the recompiled code. -fno-tree-pre: 1-3 % fewer instructions and lines to fetch (tools/line_model.py; it moves work out of loops that
# here hardly go round once). No exceptions pass through it: without the tables for them the program is 0.4 MB smaller.
RECOPT=${RECOPT--fno-tree-pre -fno-exceptions -fno-unwind-tables -fno-asynchronous-unwind-tables}
PPC=${PPC:-ppc}     # PPC=ppc_opt: the optimized code from tools/ppc_opt.py (own object folder)
B=build/3ds
O=$B/obj$OPT; [ "$PPC" = ppc ] || O=$O-$(basename "$PPC")
mkdir -p $O/ppc
[ -x "$DEVKITARM/bin/arm-none-eabi-g++" ] || { echo "devkitARM not found (INSTALL_DEVKITPRO.md)"; exit 1; }
grep -q "WII-PATCH 4h" "$PPC/ppc_context.h" || { echo "ppc/ppc_context.h lacks WII-PATCH 4h: run ./rerun_all.sh"; exit 1; }
P=$DEVKITARM/bin/arm-none-eabi-
# -Wno-format: devkitARM uint32_t is unsigned long (32-bit, same ABI as unsigned int), every %X would warn
ARCH="-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft"
DEFS="-D__3DS__ -DWII_PS_FAST_MADD"
[ "$PPC" = ppc ] || DEFS="$DEFS -DWII_FLAT_RAM ${CTXREG--DWII_CTX_REG}"     # ppc_opt/: guest RAM at a fixed address (wii_mem.h, wii_fast.h), ctx in r9 (wii_ctxreg.h; CTXREG= : not)
INC="-I $PPC -I . -I $XENON/XenonUtils -I $XENON/thirdparty/simde -I $DEVKITPRO/libctru/include"
N=$O.ninja
# the functions a frame uses stand together, in the order they are used in (tools/func_order.sh); the linker skips names it does not find.
# The start-up code stays in front: what is named here comes before the linker script's own list, and a CIA always starts at 0x100000
ORD=$B/func_order.ld
if [ "$PPC" = ppc ] || [ -n "$NO_ORDER" ]; then echo ".text : { }" > $ORD.new
else { echo ".text : {"; echo "  KEEP(*(.crt0)) KEEP(*(.init))"; sed -n 's/^\([0-9A-F]\{8\}\)$/  *(.text.fast_sub_\1)\n  *(.text.__imp__sub_\1)/p' 3ds/launcher/func_order.txt; echo "}"; } > $ORD.new; fi
cmp -s $ORD.new $ORD && rm $ORD.new || mv $ORD.new $ORD
{
  echo "rule recomp"
  echo "  command = ${P}g++ -std=c++20 $OPT $RECOPT -w -fno-strict-aliasing -mword-relocations -ffunction-sections $ARCH $DEFS $INC -c \$in -o \$out"
  echo "  description = recomp \$in"
  echo "rule cxx"
  echo "  command = ${P}g++ -std=c++20 -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-format -fno-strict-aliasing -mword-relocations -ffunction-sections $ARCH $DEFS $INC -c \$in -o \$out"
  echo "rule cc"
  echo "  command = ${P}gcc -std=gnu11 -O2 -g -Wall -Wextra -Wno-format -fno-strict-aliasing -mword-relocations -ffunction-sections $ARCH $DEFS $INC -c \$in -o \$out"
  echo "rule picasso"
  echo "  command = $DEVKITPRO/tools/bin/picasso -o \$out \$in"
  echo "rule bin2s"
  echo "  command = $DEVKITPRO/tools/bin/bin2s \$in > \$out"
  echo "rule as"
  echo "  command = ${P}gcc -x assembler-with-cpp $ARCH -c \$in -o \$out"
  echo "rule link"
  echo "  command = ${P}g++ -specs=3dsx.specs -g $ARCH -Wl,--gc-sections -Wl,--section-ordering-file=$ORD -Wl,-Map,\$out.map \$in -L $DEVKITPRO/libctru/lib -lcitro3d -lctru -lm -o \$out"
  echo "  description = link \$out"
  echo "rule smdh"
  echo "  command = $DEVKITPRO/tools/bin/smdhtool --create \"NSMBW recomp\" \"private test build\" \"wauwau\" $DEVKITPRO/libctru/default_icon.png \$out"
  echo "rule cia"
  echo "  command = $MAKEROM -f cia -o \$out -elf $B/nsmbw.elf -rsf 3ds/launcher/nsmbw.rsf -icon $B/nsmbw.smdh -exefslogo -target t"
  echo "  description = makerom \$out"
  # every runtime object depends on every runtime header: a struct change must never leave a stale object behind
  hdr=$(ls *.h 3ds/launcher/source/*.h | grep -v '^ps_vectors.h$' | tr '\n' ' ')
  objs=""
  FASTH=""; [ -f $PPC/ppc_fast.h ] && FASTH="$PPC/ppc_fast.h"
  for f in "$PPC"/*.cpp; do
    o=$O/ppc/$(basename "$f" .cpp).o
    echo "build $o: recomp $f | $PPC/ppc_recomp_shared.h $PPC/ppc_context.h $PPC/ppc_config.h $XENON/XenonUtils/wii/wii_mem.h $XENON/XenonUtils/wii/wii_ps.h $XENON/XenonUtils/wii/wii_funcs.h $XENON/XenonUtils/wii/wii_hle.h wii_fast.h wii_ctxreg.h $FASTH"
    objs="$objs $o"
  done
  for f in wii_mem wii_funcs wii_ctxreg wii_hle wii_dol wii_boot wii_trace wii_hooks wii_ios wii_os_dump wii_irq wii_wpad wii_gxfifo wii_dsp wii_dvd wii_rel wii_rel_runtime wii_modules wii_isfs wii_memstat wii_input_script wii_ax wii_axfx wii_axthread wii_dvdthread wii_audio wii_fiber wii_prof wii_gx wii_gx_batch wii_xf_layout wii_xf_fold wii_gxthread wii_sampler wii_logfile; do
    echo "build $O/$f.o: cc $f.c | $hdr"; objs="$objs $O/$f.o"
  done
  for f in wii_launcher nsmbw_hle wii_threads; do
    echo "build $O/$f.o: cxx $f.cpp | $hdr $PPC/ppc_context.h $PPC/ppc_recomp_shared.h"; objs="$objs $O/$f.o"
  done
  echo "build $O/main.o: cc 3ds/launcher/source/main.c | $hdr"; objs="$objs $O/main.o"
  echo "build $B/gx_xf.shbin: picasso 3ds/launcher/source/gx_xf.v.pica"
  echo "build $O/gx_xf_shbin.s: bin2s $B/gx_xf.shbin"
  echo "build $O/gx_xf_shbin.o: as $O/gx_xf_shbin.s"; objs="$objs $O/gx_xf_shbin.o"
  echo "build $O/gx_citro.o: cc 3ds/launcher/source/gx_citro.c | $hdr"; objs="$objs $O/gx_citro.o"
  echo "build $O/gx_direct.o: cc 3ds/launcher/source/gx_direct.c | $hdr"; objs="$objs $O/gx_direct.o"
  echo "build $O/snd_ndsp.o: cc 3ds/launcher/source/snd_ndsp.c | $hdr"; objs="$objs $O/snd_ndsp.o"
  echo "build $B/nsmbw.elf: link $objs | $ORD"
  echo "build $B/nsmbw.smdh: smdh"
  if [ -n "$FULL" ]; then
    echo "rule ciafull"
    echo "  command = $MAKEROM -f cia -o \$out -elf $B/nsmbw.elf -rsf $B/full.rsf -icon $B/full.smdh -exefslogo -target t"
    echo "rule smdhfull"
    echo "  command = $DEVKITPRO/tools/bin/smdhtool --create \"NSMBW all in one\" \"private test build, game files inside\" \"wauwau\" $DEVKITPRO/libctru/default_icon.png \$out"
    echo "build $B/full.smdh: smdhfull"
    echo "build $B/nsmbw_full.cia: ciafull $B/nsmbw.elf $B/full.smdh | $B/full.rsf $B/romfs.list"
  fi
  echo "build $B/nsmbw.cia: cia $B/nsmbw.elf $B/nsmbw.smdh | 3ds/launcher/nsmbw.rsf"
} > $N
if [ -n "$FULL" ]; then     # the folder makerom packs: hard links to his own files, no second copy
  for f in main.dol private_disc/sys/fst.bin private_rels/modules.toml private_nand/shared2/sys/SYSCONF; do [ -f $f ] || { echo "missing $f"; exit 1; }; done
  rm -rf $B/romfs; mkdir -p $B/romfs
  cp -lL main.dol $B/romfs/ && cp -rlL private_disc $B/romfs/disc && cp -rlL private_rels $B/romfs/rels && cp -rlL private_nand $B/romfs/nand || exit 1
  (cd $B/romfs && find . -type f -printf '%P %s %T@\n' | sort) > $B/romfs.new; cmp -s $B/romfs.new $B/romfs.list && rm $B/romfs.new || mv $B/romfs.new $B/romfs.list
  { sed 's/0xF4E58/0xF4E59/; s/"nsmbw3ds"/"nsmbwful"/; s/CTR-P-NSRC/CTR-P-NSRF/' 3ds/launcher/nsmbw.rsf; echo; echo "RomFs:"; echo "  RootPath: $B/romfs"; } > $B/full.rsf.new
  cmp -s $B/full.rsf.new $B/full.rsf && rm $B/full.rsf.new || mv $B/full.rsf.new $B/full.rsf
fi
ninja -f $N "$@" || exit 1
${P}size $B/nsmbw.elf
if [ -f $B/nsmbw.elf ]; then
  e=$(${P}nm $B/nsmbw.elf | awk '$3 == "_start" {print $1}')
  [ "$e" = 00100000 ] || { rm -f $B/nsmbw.cia; echo "_start is at 0x$e, not at 0x100000: the program would not start"; exit 1; }
fi
[ -f $B/nsmbw.cia ] || exit 1
python3 tools/cia_sysmode.py $B/nsmbw.cia
python3 tools/cia_code.py $B/nsmbw.cia $B/nsmbw.elf || { mv $B/nsmbw.cia $B/nsmbw.cia.bad; echo "CIA .code is not the ELF: moved to $B/nsmbw.cia.bad"; exit 1; }
python3 tools/heap_split.py $B/nsmbw.cia $B/nsmbw.elf || { mv $B/nsmbw.cia $B/nsmbw.cia.bad; echo "heap/linear split would fail at start: moved to $B/nsmbw.cia.bad"; exit 1; }
if [ -n "$FULL" ]; then
  python3 tools/cia_sysmode.py $B/nsmbw_full.cia
  python3 tools/cia_code.py $B/nsmbw_full.cia $B/nsmbw.elf && python3 tools/heap_split.py $B/nsmbw_full.cia $B/nsmbw.elf || { mv $B/nsmbw_full.cia $B/nsmbw_full.cia.bad; exit 1; }
fi
