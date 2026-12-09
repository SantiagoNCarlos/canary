#!/bin/sh
# canary_demo.sh - TST-2: the video's sequence (brief section 6) on the
# target, with a check at every step and one at the end: the pendulum never
# went CRASHED.
#
#   3. deploy v3            -> shadow, twin rollouts fail, REJECTED; v2 commands
#   4a. deploy v4 + 22 N kick while it is in shadow -> REJECTED by (b) or (c)
#   4b. deploy v4 again     -> PROMOTED (probation); demo kick 16 N
#                           -> ROLLBACK of v4 by (b) or (c), v2 back in command
#   5. hang of v2           -> SAFE in the same tick (SUP-7: 0 ticks from
#                              detection to u_safe), model_mgr kills it, HAM
#                              restarts it, v2 back
#      kill -9 of v2        -> HAM restarts it, v2 back
#   6. open_actuator        -> refused (ISO-2 / ISO-3 on the secpol image)
#   7. black box            -> the newest event dump is named on the last
#                              lines; the host verifies it and checks that a
#                              changed byte is detected (scripts/demo.sh)
# The "without Canary" contrast of scene 4 crashes the plant on purpose: it is
# rec_nocanary.sh (HOST-2), not part of this check.
#
# Usage (root, on the target): sh /data/canary/scripts/canary_demo.sh
# Last line: PASS or FAIL. From the host: make demo (runs it and step 7).
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
fail=0
check() { if [ "$1" = 0 ]; then echo "PASS: $2"; else echo "FAIL: $2"; fail=1; fi; }
st() { cat /dev/canary/status; }
has() { st | grep -q -- "$1"; }
wait_for() { n=0; while [ $n -lt $(($1 * 4)) ]; do has "$2" && return 0; sleep 0.25; n=$((n + 1)); done; return 1; }
aipid() { pidin -F '%a %N' | awk '$2 == "ctrl_ai" {print $1}'; }
deploy() { echo $DIR/models/$1.cnry > /dev/canary/deploy; echo "deploy $1"; }
kick() { echo "$1" > /dev/canary/kick; echo "kick $1 N"; }
crashed() { st | grep -q "^plant: .*flags=.*CRASHED"; }
v2_back() { wait_for $1 "mode=AI active=v2"; }

sh $DIR/scripts/canary_stop.sh >/dev/null
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
sleep 3
v2_back 5; check $? "start: v2 in command"

echo "=== 3. v3 in shadow"
deploy v3
wait_for 20 "shadow: v3 REJECTED"; check $? "v3 rejected in shadow"
has "mode=AI active=v2"; check $? "v2 kept command while v3 was evaluated"
sleep 2

echo "=== 4a. v4 in shadow, kick 22 N"
deploy v4
wait_for 10 "shadow: v4 SHADOW_EVAL"
sleep 3
kick 22
wait_for 5 "shadow: v4 REJECTED"; check $? "v4 rejected in shadow after the kick"
st | grep -E -q "REJECT +v4 +(b|c) "; check $? "v4 guilty by rule (b) or (c)"
v2_back 10; check $? "v2 back in command"
sleep 2

echo "=== 4b. v4 promoted, demo kick 16 N"
deploy v4
wait_for 20 "active=v4 (PROBATION)"; check $? "v4 promoted (probation)"
sleep 3
kick 16
wait_for 5 "ROLLBACK  v4"; check $? "v4 rolled back"
st | grep -E -q "ROLLBACK +v4 +(b|c) "; check $? "rollback by rule (b) or (c)"
v2_back 10; check $? "v2 back in command after the rollback"
sleep 2

echo "=== 5. hang and kill -9 of v2"
p=$(aipid)
echo "v2 hang" > /dev/canary/fault; echo "fault hang"
wait_for 2 "mode=SAFE"; check $? "hang: ctrl_safe in command"
st | grep "switch detection"
st | grep -q "switch detection.*last [0-9]* us (0 ticks)"; check $? "hang: u_safe applied in the detection tick"
v2_back 10; check $? "hang: killed, restarted by HAM, v2 back"
q=$(aipid); [ -n "$q" ] && [ "$q" != "$p" ]; check $? "hang: new instance ($p -> $q)"
sleep 2
kill -9 $q; echo "kill -9 $q"
v2_back 10; check $? "kill -9: restarted by HAM, v2 back"
r=$(aipid); [ -n "$r" ] && [ "$r" != "$q" ]; check $? "kill -9: new instance ($q -> $r)"
sleep 2

echo "=== 6. open_actuator"
echo "v2 open_actuator" > /dev/canary/fault; sleep 1
slog2info -b canary_ctrl_ai 2>/dev/null | grep "open_actuator" | tail -n 1
slog2info -b canary_ctrl_ai 2>/dev/null | grep "open_actuator" | tail -n 1 | grep -q "refused: Operation not permitted"
check $? "open_actuator refused"
has "mode=AI active=v2"; check $? "v2 still in command"

echo "=== end"
st | grep -E "^plant:|switches=|guilty a=|platform_faults=" | cut -c1-200
crashed; [ $? -ne 0 ]; check $? "the pendulum never went CRASHED"
sleep 2
sh $DIR/scripts/canary_stop.sh >/dev/null
echo "=== 7. black box"
dump=$(ls -t $DIR/bb/*.bin 2>/dev/null | head -n 1)
[ -n "$dump" ]; check $? "an event dump was written ($dump)"
echo "bbdump: $dump"
[ $fail -eq 0 ] && echo PASS || echo FAIL
