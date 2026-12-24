#!/bin/sh
# Several scripted runs in the test Azahar, one after the other: tools/azahar_runs.sh NAME:CIA:ARGSFILE ...
# Each ends when the launcher reports its stop (or after LIMIT s, default 240); the log goes to build/3ds_log_NAME.txt.
cd "$(dirname "$0")/.." || exit 1
L=/mnt/c/Users/user/nsmbw_test${AZ_TEST:+/$AZ_TEST}/azahar/user/sdmc/nsmbw/log.txt
for r in "$@"; do
  n=${r%%:*}; x=${r#*:}; c=${x%%:*}; a=${x#*:}
  sh tools/azahar_test.sh "$c" < "$a" > build/azahar_runs_out$AZ_TEST.txt 2>&1 &
  t0=$(date +%s); sleep 15
  while [ $(($(date +%s) - t0)) -lt "${LIMIT:-240}" ]; do grep -q '^==== stop' $L 2>/dev/null && break; sleep 2; done
  sleep 4; python3 tools/log_unwrap.py $L build/3ds_log_$n.txt; sh tools/azahar_test_stop.sh </dev/null | tail -1; wait
  echo "$n: $(($(date +%s) - t0)) s, $(grep '^==== stop' build/3ds_log_$n.txt || echo 'NO STOP LINE')"
done
