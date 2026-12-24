#!/bin/bash
# Proof run for tools/ppc_opt.py: the game with ppc/ and with the optimized code, no real clock, guest RAM compared every
# EVERY retraces. Both test builds clear every new stack frame first: the game copies a few uninitialized locals into its
# structures, and that garbage is a saved register in ppc/ and something else in ppc_opt/.
# Both run with MEM2 and the locked cache moved (WII_FLAT_RAM, wii_mem.h); ppc/ goes through the range-checked accesses.
# REG=1: the optimized build with ctx in a processor register like on the 3DS (wii_ctxreg.h; g++).
#   tools/lockstep.sh [RETRACES 4000] [EVERY 20] [extra ppc_opt.py options]     Needs his private_* folders; skips without.
cd "$(dirname "$0")/.." || exit 1
N=${1:-4000}; EVERY=${2:-20}; shift 2
[ -f main.dol ] && [ -d private_disc ] && [ -d ppc ] || { echo "SKIPPED: no game files"; exit 0; }
PRESS=${PRESS:-"A@300-1250/90,DOWN@1700:10,2@1900-40000/120"}
clear_frames(){ python3 - $1 $2 <<'P'
import sys,os,glob,re
a,b=sys.argv[1:]; os.makedirs(b,exist_ok=True); n=0
for f in glob.glob(a+'/*'):
    t=open(f).read()
    if f.endswith('.cpp'):
        t,k=re.subn(r'((?:PPC_STORE_U32(?:_INL)?|wii_f_st32)\(ea, (?:ctx\.r1\.u32|r1)\);)',lambda m:('wii_frame_clear(ea, ctx.r1.u32); ' if 'ctx' in m.group(1) else 'wii_frame_clear(ea, r1); ')+m.group(1),t); n+=k
        t,j=re.subn(r'(\tea = -\d+ \+ r1;\n)(\tr1 = ea;\n)',r'\1\twii_frame_clear(ea, r1);\n\2',t); k+=j; n+=j       # ppc_opt.py left the back chain out
        if sys.argv[1]=='ppc':     # the moved locked cache, as ppc_opt.py does it
            t=re.sub(r'PPC_FUNC_IMPL\(__imp__sub_(?:801AC5D0|801AC6E0|80250230|80250710|8025A520)\) \{.*?\n\}\n',lambda m:m.group(0).replace('.s64 = -536870912;',f'.s64 = {0x85200000-(1<<32)};'),t,flags=re.S)
        if k: t=t.replace('#include "ppc_recomp_shared.h"','#include "ppc_recomp_shared.h"\nstatic inline void wii_frame_clear(uint32_t a, uint32_t e) { if (e - a < 0x10000) if (uint8_t* h = wii_translate(a, e - a)) memset(h, 0, e - a); }',1)
    q=os.path.join(b,os.path.basename(f))
    if not os.path.exists(q) or open(q).read()!=t: open(q,'w').write(t)
print(f'{b}: {n} frames cleared')
P
}
python3 tools/ppc_opt.py --out build/ls_src_opt0 "$@" || exit 1
clear_frames ppc build/ls_src_ref; clear_frames build/ls_src_opt0 build/ls_src_opt
for x in ref opt; do
  R=; b=build/ls_$x; [ $x = opt ] && [ -n "$REG" ] && { R=-DWII_CTX_REG; b=${b}_reg; export CXX=g++ CC=gcc; }
  PPC=build/ls_src_$x OPT=${OPT:--O1} TRACE=0 EXTRA="-DWII_PS_FAST_MADD -DWII_FLAT_RAM $LSX $R" B=$b ./build_launcher.sh 2>&1 | grep -E 'error|warning|link'
done
run(){ rm -rf build/saves_ls$1; cp -r private_saves build/saves_ls$1
  build/ls_$1${2}/wii_launcher main.dol --disc private_disc --rels private_rels --nand private_nand --saves build/saves_ls$1 --lockstep build/lock_$1.bin --lockstep-every $EVERY --timeout 1500 --press "$PRESS" --stop-at-retrace $N > build/lock_$1.txt 2>&1; }
run ref "" & run opt ${REG:+_reg} & wait
python3 tools/lockstep_cmp.py build/lock_ref.bin build/lock_opt.bin
