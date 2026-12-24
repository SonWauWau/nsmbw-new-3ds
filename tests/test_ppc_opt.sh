#!/bin/sh
# ppc_opt/ must be what tools/ppc_opt.py makes from today's ppc/ and nsmbw_hle.cpp (a new WII_HOOK changes what a call may read
# and write: with an old ppc_opt/ the hook would get stale registers). And every hooked function must still be called through its
# hookable name. Says nothing about the code being right: that is tools/lockstep.sh (RAM compared frame by frame with ppc/).
cd "$(dirname "$0")" || exit 1
[ -d ppc ] && [ -d ppc_opt ] || { echo "SKIP: no ppc/ or ppc_opt/"; exit 0; }
O=build/ppc_opt_check; rm -rf $O
python3 tools/ppc_opt.py --out $O > build/ppc_opt_check.txt 2>&1 || { tail -5 build/ppc_opt_check.txt; echo "FAIL: ppc_opt.py"; exit 1; }
if diff -rq $O ppc_opt > build/ppc_opt_check.diff; then echo "ppc_opt/ is current ($(ls ppc_opt | wc -l) files)"; rm -rf $O
else head -5 build/ppc_opt_check.diff; echo "FAIL: ppc_opt/ is not what tools/ppc_opt.py makes now: run python3 tools/ppc_opt.py"; exit 1; fi
