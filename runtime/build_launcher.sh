#!/bin/sh
# Builds the host launcher (bring-up, x86-64 WSL) from the recompiled ppc/ output.
#   ./build_launcher.sh            -O0 (fast compile, matches the first link test)
#   OPT=-O1 ./build_launcher.sh    faster guest code, slower compile
#   OPT=-O2 TRACE=0 EXTRA=-DWII_PS_FAST_MADD B=build/launcher_prof ./build_launcher.sh
#                                  profiling proxy for the 3DS: no call tracing, 3DS PS flag, own build dir
# Needs clang, ninja and ~/XenonRecomp (override with XENON=...). Output: build/launcher/wii_launcher
cd "$(dirname "$0")" || exit 1
XENON=${XENON:-$HOME/XenonRecomp}
OPT=${OPT:--O0}
B=${B:-build/launcher}
TRACE=${TRACE:-1}
EXTRA=${EXTRA:-}
PPC=${PPC:-ppc}     # ppc_opt = the optimized code (tools/ppc_opt.py)
CXX=${CXX:-clang++}; CC=${CC:-clang}     # CXX=g++ CC=gcc EXTRA="-DWII_CTX_REG ..": ctx in a register, like the 3DS build (wii_ctxreg.h)
mkdir -p "$B"; exec 9>"$B/.build_lock"; flock 9      # tests side by side use the same folder: the first builds, the others find it done
if [ "$TRACE" = 0 ]; then TR=""; else TR="-include wii_trace.h -DWII_TRACE_RECOMP"; fi
mkdir -p $B/ppc
[ -f $PPC/ppc_recomp_shared.h ] || { echo "ppc/ missing: run XenonRecomp first"; exit 1; }
[ -d "$XENON/thirdparty/simde" ] || { echo "simde not found under $XENON/thirdparty"; exit 1; }
N=$B/build.ninja
{
  echo "inc = -I $PPC -I . -I $XENON/XenonUtils -I $XENON/thirdparty/simde"
  echo "rule recomp"
  echo "  command = $CXX -std=c++20 $OPT -g0 -w -fno-strict-aliasing $EXTRA \$inc $TR -c \$in -o \$out"
  echo "  description = recomp \$in"
  echo "rule cxx"
  echo "  command = $CXX -std=c++20 -O1 -g -Wall -Wextra -Wno-unused-parameter $EXTRA \$inc -c \$in -o \$out"
  echo "rule cc"
  echo "  command = $CC -std=c11 -O1 -g -Wall -Wextra $EXTRA -I . -c \$in -o \$out"
  echo "rule link"
  echo "  command = $CXX \$in -o \$out -lpthread -lm"
  echo "  description = link \$out"
  hdr=$(ls *.h | grep -v '^ps_vectors.h$' | tr '\n' ' ')    # all runtime headers: no stale objects after a struct change
  objs=""
  FASTH="wii_fast.h wii_ctxreg.h"; [ -f $PPC/ppc_fast.h ] && FASTH="$FASTH $PPC/ppc_fast.h"
  for f in $PPC/*.cpp; do
    o=$B/ppc/$(basename "$f" .cpp).o
    echo "build $o: recomp $f | wii_trace.h $FASTH $PPC/ppc_recomp_shared.h $PPC/ppc_context.h $PPC/ppc_config.h $XENON/XenonUtils/ppc_context.h $XENON/XenonUtils/wii/wii_mem.h $XENON/XenonUtils/wii/wii_ps.h $XENON/XenonUtils/wii/wii_funcs.h $XENON/XenonUtils/wii/wii_hle.h wii_fast.h"
    objs="$objs $o"
  done
  for f in wii_mem wii_funcs wii_ctxreg wii_hle wii_dol wii_boot wii_trace wii_hooks wii_ios wii_os_dump wii_irq wii_wpad wii_gxfifo wii_dsp wii_dvd wii_rel wii_modules wii_isfs wii_memstat wii_input_script wii_ax wii_axfx wii_axthread wii_dvdthread wii_audio wii_fiber wii_prof wii_gx wii_gx_soft wii_gxthread wii_sampler; do
    echo "build $B/$f.o: cc $f.c | $hdr"; objs="$objs $B/$f.o"
  done
  echo "build $B/wii_rel_runtime.o: cc wii_rel_runtime.c | wii_rel.h wii_mem.h"; objs="$objs $B/wii_rel_runtime.o"
  echo "build $B/wii_launcher.o: cxx wii_launcher.cpp | $hdr $PPC/ppc_recomp_shared.h"
  echo "build $B/nsmbw_hle.o: cxx nsmbw_hle.cpp | $hdr $PPC/ppc_recomp_shared.h"
  echo "build $B/wii_threads.o: cxx wii_threads.cpp | $hdr $PPC/ppc_context.h"
  echo "build $B/wii_launcher: link $objs $B/wii_launcher.o $B/nsmbw_hle.o $B/wii_threads.o"
} > $N
ninja -f $N "$@"
