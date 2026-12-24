#!/bin/bash
# azahar_level.sh CIA LEVEL TAG STOP "extra": LEVEL in 1-1's place, walking right, in Azahar with 800 columns as on the 2DS
cd /home/user/wii_recomp; N=/mnt/c/Users/user/nsmbw_test/azahar/user/sdmc/nsmbw; D=build/w/d$2; T=$3
P="--press A@300-20000/90 --press-at worldSelectMapGuide DOWN@390:10,2@590-20000/120 --press-at preGame ${WALK:-DOWN+1@60:1500,2@100-1500/70:25}"
put(){ for f in files/Stage/01-01.arc files/Stage/$2.arc sys/fst.bin; do chmod u+w $N/disc/$f; cp -L $1/$f $N/disc/$f; done; }
put $D $2; rm -rf $N/probe/*; [ -f $N/log.txt ] && mv $N/log.txt $N/log_old.txt
echo "main.dol --disc disc --rels rels --nand nand --saves saves --timeout 900 $P --gx-wide --stop-at-retrace $4 --gx-probe-save --gx-probe-every 300 $5" | SAVES=build/saves_c12 tools/azahar_test.sh $1 > build/az_t44_$T.txt 2>&1 &
for i in $(seq 1 180); do sleep 5; grep -aq "^==== stop" $N/log.txt 2>/dev/null && break; done
sleep 3; cp $N/log.txt build/3ds_log_t44_$T.txt; rm -rf build/probe44_$T; cp -r $N/probe build/probe44_$T
tools/azahar_test_stop.sh </dev/null; sleep 3; put private_disc $2
grep -a "^==== stop" build/3ds_log_t44_$T.txt | cut -c1-200; ls build/probe44_$T | wc -l
python3 tools/log_unwrap.py build/3ds_log_t44_$T.txt build/w/az_$T.txt
grep -a "live buttons" build/w/az_$T.txt | head -2
python3 - build/w/az_$T.txt <<'P'
import re,sys
s=open(sys.argv[1],errors='replace').read()
for r in sorted(set(int(x) for x in re.findall(r'retrace (\d+), GX frames drawn',s))):
    a=re.search(rf'retrace {r}, GX per drawn frame, not drawn.*?([\d.]+) copies made.*?queue started anew (\d+) times \((\d+) forced',s); b=re.search(rf'retrace {r}, GX frames drawn (\d+).*?copy failed (\d+), old copies given back (\d+),.*?VRAM free (\d+) KB',s); c=re.search(rf'retrace {r}, GX textures.*?copy targets (\d+) made (\d+) reused (\d+) deleted',s)
    print(r,'drawn',b and b[1],'copies/frame',a and a[1],'anew',a and a[2],'forced',a and a[3],'failed',b and b[2],'given back',b and b[3],'VRAM free KB',b and b[4],'targets made/reused/deleted',c and c.groups())
P
