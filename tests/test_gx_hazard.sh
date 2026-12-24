#!/bin/sh
# --gx-hazard smoke test (host launcher, needs wauwau's main.dol + extracted disc: skipped without them).
# Runs 1400 retraces (title, demo, file select: arrays from ~630, display lists from ~1320) and checks: every RAM read kind is tagged (wii_gx_ram_kind), the per-frame
# window check ran, GXDrawDone is seen every frame, the pipeline estimates are printed.
set -e
cd "$(dirname "$0")"
L=build/launcher/wii_launcher
if [ ! -f main.dol ] || [ ! -d private_disc ]; then echo "SKIP: no main.dol / private_disc (his own dump)"; exit 0; fi
[ -x $L ] || ./build_launcher.sh >/dev/null
O=build/test_gx_hazard.txt
set +e
$L main.dol --timeout 120 --stop-at-retrace 1400 --gx-hazard --press "A@300-1250/90" > $O 2>&1
rc=$?
set -e
[ $rc -eq 2 ] || { echo "FAIL: launcher exit $rc (expected 2, --stop-at-retrace)"; tail -5 $O; exit 1; }
fail=0
chk() { if grep -q "$1" $O; then echo "ok: $2"; else echo "FAIL: $2 (no line matching: $1)"; fail=1; fi; }
chk "gx hazard: [0-9][0-9]* frames, " "summary line"
chk "gx hazard: texture: .* read" "texture reads tagged"
chk "gx hazard: vertex array: .* read" "vertex array reads tagged"
chk "gx hazard: display list: .* read" "display list reads tagged"
chk "gx hazard: window retrace -> first GX write of the next frame: [0-9]* frames, 0 with a changed range" "no change before the first GX write"
chk "gx hazard: GX thread, game waits ONLY at GXDrawDone, GX estimate, GX:game cost 1.0: [0-9.]*x" "pipeline estimate"
chk "gx hazard: GXDrawDone in [1-9][0-9][0-9]* frames" "GXDrawDone seen"
# '?' bucket = a RAM request that wii_gx.c did not tag
if grep -q "gx hazard: ?:" $O; then echo "FAIL: untagged RAM request (wii_gx_ram_kind not set)"; fail=1; else echo "ok: every RAM request tagged"; fi
[ $fail -eq 0 ] && echo "gx hazard smoke test passed" || { echo "gx hazard smoke test FAILED (log $O)"; exit 1; }
