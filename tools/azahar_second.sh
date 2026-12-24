#!/bin/sh
# A second copy of Claude's test Azahar (C:\Users\user\nsmbw_test\azahar -> ...\two\azahar) for functional runs side by side
# (AZ_TEST=two in front of tools/azahar_test.sh, azahar_runs.sh). ~4 s, 620 MB; it holds the game files too: "delete" removes it again.
T='C:\Users\user\nsmbw_test'; W=/mnt/c/Users/user/nsmbw_test/two
if [ "$1" = delete ]; then
  AZ_TEST=two sh "$(dirname "$0")/azahar_test_stop.sh" </dev/null; [ -f $W/azahar/azahar.exe ] && rm -rf $W && echo "second test copy deleted"; exit
fi
cd /mnt/c/Users/user/nsmbw_test && mkdir -p two || exit 1
powershell.exe -NoProfile -Command "robocopy '$T\\azahar' '$T\\two\\azahar' /E /R:0 /W:0 /MT:8 /NFL /NDL /NJH /NJS /XF log.txt sound.wav azahar_log.txt azahar_log.old.txt /XD probe" >/dev/null
C=$W/azahar/user/config/qt-config.ini
sed -i 's/nsmbw_test\\\\azahar/nsmbw_test\\\\two\\\\azahar/g' $C
grep -q '^sdmc_directory=.*two' $C && grep -q '^nand_directory=.*two' $C && echo "second test copy ready" || { echo "qt-config.ini still points to the first copy"; exit 1; }
