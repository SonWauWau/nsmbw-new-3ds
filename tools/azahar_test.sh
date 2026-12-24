#!/bin/sh
# Installs a CIA into Claude's separate test copy of Azahar (C:\Users\user\nsmbw_test, own config, saves and SD folder, muted)
# and runs it with the args.txt given on stdin. wauwau's Azahar is not touched. Run it in the background:
#   printf '%s\n' 'main.dol --disc disc ...' | tools/azahar_test.sh build/3ds/nsmbw.cia        log: .../user/sdmc/nsmbw/log.txt
# SAVES=build/saves_c12: another saves folder (that one: 1-1 and 1-2 cleared, open paths on the map).
# A second copy for functional runs side by side: AZ_TEST=two (the folder nsmbw_test\two). Not for speed runs.
T=/mnt/c/Users/user/nsmbw_test${AZ_TEST:+/$AZ_TEST}; W="C:/Users/user/nsmbw_test${AZ_TEST:+/$AZ_TEST}"; N=$T/azahar/user/sdmc/nsmbw
sh "$(dirname "$0")/azahar_test_stop.sh" </dev/null     # powershell would eat the args on stdin
cat > $N/args.txt; [ -s $N/args.txt ] || { echo "no args on stdin"; exit 1; }; rm -f $N/sound.wav
if [ -n "$KEEP_LOG" ]; then sed -i "s/^==== stop/=== earlier stop/" $N/log.txt   # the next start reads the last log (gx_variant.h)
else rm -f $N/log.txt; fi
 rm -rf $N/saves; cp -r "$(dirname "$0")/../${SAVES:-build/azahar_backup_cia31/saves}" $N/saves
cp "$1" $T/test.cia; cd $T || exit 1
find azahar/user/sdmc/Nintendo* -name '*.app' -delete 2>/dev/null
timeout 120 ./azahar/azahar.exe -i "$(echo "$W/test.cia" | tr / '\\')" 2>&1 | tail -1
APP=$(find azahar/user/sdmc/Nintendo* -name '*.app' | head -1); [ -n "$APP" ] || { echo "not installed"; exit 1; }
exec ./azahar/azahar.exe $AZAHAR_OPTS "$(echo "$W/$APP" | tr / '\\')"
