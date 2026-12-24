#!/bin/sh
# Whole pipeline after an emitter/upstream change: patch XenonRecomp (idempotent), rebuild it, run every test,
# regenerate ppc/, rebuild + run the launcher, print the stop. Needs ~/XenonRecomp (override with XENON=...).
cd "$(dirname "$0")" || exit 1
XENON=${XENON:-$HOME/XenonRecomp}
set -e
[ -f private_nand/shared2/sys/SYSCONF ] || { echo "private_nand/ missing: run python3 nand_import.py \"<Dolphin Emulator>/Wii\""; exit 1; }
[ -f private_disc/sys/fst.bin ] || { echo "private_disc/ missing: run python3 disc_import.py <extracted data partition>"; exit 1; }
python3 apply_wii_patch.py "$XENON" | tail -1
for f in fix_function_analyze fix_overlap fix_ps_analyze fix_merge fix_merge2 fix_merge3 fix_entries fix_tailcall fix_pointers fix_bdnz fix_undecodable fix_gpr32 fix_div fix_rdtsc_arm; do
  python3 upstream_fixes/$f.py "$XENON" | tail -1
done
ninja -C "$XENON/build" | tail -1
XENONRECOMP_DIR="$XENON" ./run_all_tests.sh > build/tests.txt 2>&1 || { tail -20 build/tests.txt; echo "TESTS FAILED (full log: build/tests.txt)"; exit 1; }
tail -1 build/tests.txt
# REL modules: decompress + prelink into module RAM (deterministic; XenonRecomp reads private_rels/modules.toml)
build/rel_prelink rels_layout.txt private_rels | tail -1
# Regenerate into an empty ppc/: XenonRecomp never deletes files, and fewer functions (e.g. after a merge
# fix) means fewer ppc_recomp.N.cpp, so a leftover file duplicates definitions at link time. Unchanged
# files get their old mtime back so the launcher build stays incremental.
rm -rf build/ppc_old && mv ppc build/ppc_old && mkdir ppc
"$XENON/build/XenonRecomp/XenonRecomp" nsmbw.toml "$XENON/XenonUtils/ppc_context.h" > build/xenon_log.txt 2>&1
python3 tools/hot_inline.py ppc hot_functions.txt   # inline guest memory access in the hot functions (3DS speed)
for f in ppc/*; do o=build/ppc_old/${f#ppc/}; if [ -f "$o" ] && cmp -s "$f" "$o"; then touch -r "$o" "$f"; fi; done
rm -rf build/ppc_old
echo "XenonRecomp: $(grep -c 'undecodable word' build/xenon_log.txt) undecodable words (trap), $(grep -c 'Unable to decode\|Unrecognized\|RC bit enabled' build/xenon_log.txt) silent/unrecognized/missing-CR (must be 0)"
python3 test_gpr32_audit.py | tail -1; python3 test_gpr32_audit.py > /dev/null || { python3 test_gpr32_audit.py | grep FAIL; echo "GPR32 AUDIT FAILED"; exit 1; }
XENON="$XENON" ./build_launcher.sh | tail -1
set +e
# frames = guest retrace count. A every 1.5 s through title / file / players / cutscene to the World 1 map (~1320),
# DOWN (= screen right, remote held sideways) walks to 1-1, 2 every 2 s enters it (~2035); Mario stands still and
# dies (~2923, down_lr stream), back to the map (~3068).
build/launcher/wii_launcher main.dol --timeout 60 --press "A@300-1250/90,DOWN@1700:10,2@1900-6000/120" > build/launcher_run.txt 2>&1
echo "launcher exit $?"
sed -n '/==== stop/,/^guest registers/p' build/launcher_run.txt   # stop reason + call stack only
grep 'guest calls\|guest threads\|VI retraces\|AI interrupts\|^DVD:' build/launcher_run.txt
echo "last file read: $(grep 'dvd read' build/launcher_run.txt | grep -v STRM_ | tail -1 | awk '{print $3}')"
echo "course entered (preGame.arc) at retraces: $(grep 'dvd read files/Layout/preGame/preGame.arc' build/launcher_run.txt | awk '{print $NF}' | tr '\n' ' ')"
echo "Mario died (down_lr stream) at retraces: $(grep 'dvd read files/Sound/stream/down_lr' build/launcher_run.txt | awk '{print $NF}' | tr '\n' ' ')"
echo "r1 not restored: $(grep -c 'r1 not restored' build/launcher_run.txt) (1 expected: __init_registers)"
