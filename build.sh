#!/bin/sh
# Everything in one go: your own game files in, nsmbw.cia out.
#   ./build.sh <extracted data partition> <Dolphin Emulator/Wii folder> [SD card root]
# Data partition: in Dolphin, right-click the game > Properties > Filesystem > Data Partition > Extract Entire Partition.
# With an SD card root the game files are copied to <SD>/nsmbw/ too. Running it again continues where it can.
set -e
[ $# -ge 2 ] || { sed -n '3,5s/^# *//p' "$0"; exit 1; }
DISC=$(cd "$1" && pwd) || { echo "no such folder: $1"; exit 1; }
WII=$(cd "$2" && pwd) || { echo "no such folder: $2"; exit 1; }
SD=; [ -z "$3" ] || SD=$(cd "$3" && pwd) || { echo "no such folder: $3"; exit 1; }
cd "$(dirname "$0")"; TOP=$PWD
XENON=${XENON:-$HOME/XenonRecomp}; export XENON
say() { printf '\n== %s\n' "$*"; }

say "checking the tools"
missing=
for t in git clang clang++ gcc g++ cmake ninja python3; do command -v $t >/dev/null || missing="$missing $t"; done
[ -z "$missing" ] || { echo "install first:$missing   (Ubuntu: sudo apt install git clang gcc g++ cmake ninja-build python3)"; exit 1; }
. runtime/devkit_env.sh
[ -x "$DEVKITARM/bin/arm-none-eabi-g++" ] || { echo "devkitARM not found: see docs/INSTALL_DEVKITPRO.md"; exit 1; }
[ -x "$MAKEROM" ] || { echo "makerom not found: get it from github.com/3DSGuy/Project_CTR/releases and put it in your PATH"; exit 1; }

./setup.sh >/dev/null; cd build/tree; mkdir -p build ppc private_rels

say "1/6 your game files"
[ -f private_disc/sys/fst.bin ] || python3 disc_import.py "$DISC"
[ -f private_nand/shared2/sys/SYSCONF ] || python3 nand_import.py "$WII"
cp -p private_disc/sys/main.dol main.dol

say "2/6 XenonRecomp (first time: download and build)"
[ -d "$XENON/.git" ] || { git clone https://github.com/hedge-dev/XenonRecomp "$XENON" && git -C "$XENON" checkout -q ddd128b && git -C "$XENON" submodule update --init --recursive; }
python3 apply_wii_patch.py "$XENON" > build/patch.log || { cat build/patch.log; exit 1; }
for f in fix_function_analyze fix_overlap fix_ps_analyze fix_merge fix_merge2 fix_merge3 fix_entries fix_tailcall fix_pointers fix_bdnz fix_undecodable fix_gpr32 fix_div fix_rdtsc_arm; do
  python3 upstream_fixes/$f.py "$XENON" >> build/patch.log || { tail -5 build/patch.log; exit 1; }
done
[ -f "$XENON/build/build.ninja" ] || cmake -S "$XENON" -B "$XENON/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ > build/cmake.log 2>&1 || { tail -20 build/cmake.log; exit 1; }
ninja -C "$XENON/build" > build/xenon_build.log || { tail -20 build/xenon_build.log; exit 1; }

say "3/6 game modules"
gcc -std=c11 -O2 wii_rel.c wii_lz.c rel_prelink.c -o build/rel_prelink
build/rel_prelink rels_layout.txt private_rels > build/rels.log || { tail -5 build/rels.log; exit 1; }

say "4/6 translating the game to C++"
"$XENON/build/XenonRecomp/XenonRecomp" nsmbw.toml "$XENON/XenonUtils/ppc_context.h" > build/xenon_log.txt 2>&1 || { tail -20 build/xenon_log.txt; exit 1; }
[ -f ppc/ppc_func_mapping.cpp ] || { tail -20 build/xenon_log.txt; exit 1; }
python3 tools/hot_inline.py ppc hot_functions.txt
python3 tools/ppc_opt.py > build/ppc_opt.log || { tail -20 build/ppc_opt.log; exit 1; }

say "5/6 building for the 3DS (takes a while)"
PPC=ppc_opt ./3ds/launcher/build_3ds.sh > build/3ds_build.log 2>&1 || { tail -30 build/3ds_build.log; exit 1; }
cp build/3ds/nsmbw.cia "$TOP/nsmbw.cia"

say "6/6 SD card"
if [ -n "$SD" ]; then 3ds/launcher/make_sd.sh "$SD"; else echo "skipped (no SD card folder given)"; fi

say "done: $TOP/nsmbw.cia"
