#!/bin/sh
# Where the ARM code of a 3DS build spends its time in the test Azahar (program counter samples through its GDB port):
#   tools/azahar_prof.sh NAME CIA ARGSFILE WAIT SECONDS      WAIT: s after the start (emulator time runs slower while sampling)
# -> build/3ds_pc_NAME.txt; then tools/azahar_pc_report.py build/3ds/nsmbw.elf build/3ds_pc_NAME.txt   (the ELF of that very CIA)
cd "$(dirname "$0")/.." || exit 1
T=/mnt/c/Users/user/nsmbw_test
AZAHAR_OPTS="-g 24689" sh tools/azahar_test.sh "$2" < "$3" > build/azahar_runs_out.txt 2>&1 &
cp tools/azahar_pc.py $T/azahar_pc.py
( cd $T && timeout $(($4 + $5 + 60)) python.exe azahar_pc.py pc.txt "$5" "$4" )
cp $T/pc.txt build/3ds_pc_$1.txt; cp $T/azahar/user/sdmc/nsmbw/log.txt build/3ds_log_pc_$1.txt
sh tools/azahar_test_stop.sh </dev/null | tail -1; wait
grep -c . build/3ds_pc_$1.txt; grep '^stage' build/3ds_log_pc_$1.txt; tail -1 build/3ds_log_pc_$1.txt | cut -c1-120
