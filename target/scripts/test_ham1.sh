#!/bin/sh
# test_ham1.sh - HAM-1: HAM restarts a ctrl_ai instance that crashes or hangs.
#
#   1. start the system with v2 active (AI=v2 SUP_ARGS="-a v2"), HAM first
#   2. crash: kill -SEGV the instance -> HAM restarts it (new pid), the
#      supervisor re-opens canary/ai/v2 and the AI flies the loop again
#   3. hang: SIGUSR1 -> the instance hangs inside a request, the supervisor
#      switches to ctrl_safe in that tick, the heartbeat stops, HAM kills the
#      instance after miss_high beats and restarts it
#   4. the plant never CRASHED
#
# Prints PASS/FAIL lines and the HAM/slog2 evidence. Run as root on the target:
#   sh /data/canary/scripts/test_ham1.sh
#
# Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
fail=0
check() { if [ "$1" = 0 ]; then echo "PASS: $2"; else echo "FAIL: $2"; fail=1; fi; }
aipid() { pidin -p ctrl_ai -F '%a' 2>/dev/null | grep -v -i pid | head -n 1 | tr -d ' '; }
mode() { $BIN/canary_stat 2>/dev/null | sed -n 's/.*mode=\([A-Z_]*\).*/\1/p' | head -n 1; }

sh $DIR/scripts/canary_stop.sh >/dev/null
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh
sleep 3
p0=$(aipid)
echo "ctrl_ai v2 pid $p0, mode $(mode)"
[ -n "$p0" ]; check $? "ctrl_ai v2 running"
[ -d /proc/ham/canary_ai_v2 ]; check $? "entity canary_ai_v2 in /proc/ham"

echo "--- crash: kill -SEGV $p0"
kill -SEGV $p0
sleep 3
p1=$(aipid)
echo "after crash: pid $p1, mode $(mode)"
[ -n "$p1" ] && [ "$p1" != "$p0" ]; check $? "HAM restarted ctrl_ai after the crash ($p0 -> $p1)"
sleep 2
[ "$(mode)" = "AI" ]; check $? "supervisor back on the AI after the restart"

echo "--- hang: kill -USR1 $p1"
kill -USR1 $p1
sleep 1
m=$(mode)
echo "1 s after the hang: mode $m"
[ "$m" != "AI" ]; check $? "supervisor left the hung AI"
i=0
p2=$p1
while [ $i -lt 10 ]; do
    sleep 1
    p2=$(aipid)
    [ -n "$p2" ] && [ "$p2" != "$p1" ] && break
    i=$((i + 1))
done
echo "after the hang: pid $p2 (+$((i + 2)) s)"
[ -n "$p2" ] && [ "$p2" != "$p1" ]; check $? "HAM killed and restarted the hung ctrl_ai ($p1 -> $p2)"
sleep 3
[ "$(mode)" = "AI" ]; check $? "supervisor back on the AI after the second restart"

$BIN/canary_stat | grep -q CRASHED; [ $? -ne 0 ]; check $? "plant never CRASHED"

echo "--- /proc/ham/canary_ai_v2"
ls /proc/ham/canary_ai_v2 2>&1
cat /proc/ham/canary_ai_v2/.state 2>/dev/null || cat /proc/ham/canary_ai_v2 2>/dev/null
echo "--- ham.log (tail)"
tail -n 25 $DIR/log/ham.log
echo "--- slog2 (ctrl_ai, supervisor)"
slog2info 2>/dev/null | grep -E 'canary_ctrl_ai|canary_supervisor' | grep -E 'HAM|hang|switch|SAFE|AI |reopen|open|restart' | tail -n 25
$BIN/canary_stat
sh $DIR/scripts/canary_stop.sh
[ $fail -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $fail
