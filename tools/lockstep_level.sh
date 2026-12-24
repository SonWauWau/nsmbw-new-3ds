#!/bin/bash
# lockstep_level.sh LEVEL: old against new code in one level (RAM every 20 retraces)
cd /home/user/wii_recomp; l=$1; D=build/w/d$l; [ $l = map ] && D=private_disc; o=build/w/ls/$l; mkdir -p build/w/ls
for x in ref opt_reg; do ( rm -rf $o.$x.saves; cp -r private_saves $o.$x.saves
  P="DOWN@790:10,2@990-20000/120"; [ $l = map ] && P="DOWN@790-20000/300:60,UP@940-20000/300:60"
  timeout 1500 build/ls_$x/wii_launcher main.dol --disc $D --rels private_rels --nand private_nand --saves $o.$x.saves --lockstep $o.$x.bin --lockstep-every 20 --timeout 1400 --press "A@300-20000/90" --press-at worldSelectMapGuide "$P" \
   --press-at preGame "DOWN@240-20000/200:180,2@270-20000/90:25,SHAKE@400-20000/260:20" --stop-at-retrace ${N:-3600} > $o.$x.txt 2>&1; rm -rf $o.$x.saves ) & done; wait
echo "$l: $(python3 tools/lockstep_cmp.py $o.ref.bin $o.opt_reg.bin | tail -1) level loads $(grep -c 'Stage/01-01.arc.*-> 0x82E' $o.opt_reg.txt)"; rm -f $o.ref.bin $o.opt_reg.bin
