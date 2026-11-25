#!/bin/sh
# test_bb.sh - BB-1, BB-2 and HAM-2 on the target.
#   1. per-tick cost of the black box append (< 5 % of the 10 ms period)
#   2. HAM-2: a crash of v2 -> HAM's death pulse -> HAM event record -> the
#      blackbox process writes an event dump containing it
#   3. BB-2: kill -9 of the supervisor -> a supervisor-lost dump with the
#      last records (its last tick is printed for the host-side check)
#   4. a restarted supervisor continues the same chain (START record)
# Dumps are verified on the host: make bbfetch (host/bbverify.py).
# Run as root on the target: sh /data/canary/scripts/test_bb.sh
#
# Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
fail=0
check() { if [ "$1" = 0 ]; then echo "PASS: $2"; else echo "FAIL: $2"; fail=1; fi; }
aipid() { pidin -p $1 -F '%a' 2>/dev/null | grep -v -i pid | head -n 1 | tr -d ' '; }

sh $DIR/scripts/canary_stop.sh >/dev/null
rm -f $DIR/bb/*.bin
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
sleep 5
echo "=== 1. cost"
$BIN/canary_stat -e 0 | grep -E "^blackbox"
mean=$($BIN/canary_stat -e 0 | sed -n 's/.*(\([0-9.]*\) % of the period).*/\1/p')
echo "$mean" | awk '{exit !($1 < 5.0)}'; check $? "mean append cost < 5 % of the period ($mean %)"

echo "=== 2. HAM-2: crash v2"
kill -SEGV $(aipid ctrl_ai)
sleep 7
ls $DIR/bb/
slog2info -b canary_blackbox | grep -q "trigger HAM v2"; check $? "the HAM death pulse of v2 reached the black box (trigger seen)"
ls $DIR/bb/ | grep -q "_v2.bin"; check $? "an event dump covering it was written (triggers close together share one window)"

echo "=== 3. kill -9 supervisor"
sleep 2
kill -9 $(aipid supervisor)
sleep 1.5
$BIN/canary_stat -e 0 | grep -E "^supervisor: tick" | sed 's/ mode=.*//'
ls $DIR/bb/ | grep -q "supervisor-lost.bin"; check $? "supervisor-lost dump written"
pidin -p blackbox -F "%a %N" | grep -q blackbox; check $? "blackbox survived the supervisor"

echo "=== 4. restart the supervisor"
SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
sleep 6.5
slog2info -b canary_supervisor | grep "continuing the chain" | tail -n 1
slog2info -b canary_blackbox | tail -n 8
ls -l $DIR/bb/
sh $DIR/scripts/canary_stop.sh >/dev/null
[ $fail -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $fail
