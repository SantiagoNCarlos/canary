#!/bin/sh
# test_ai5_faults.sh - AI-5 and SUP-7 on the target: every fault of the real
# ctrl_ai is triggered from /dev/canary/fault, the supervisor answers it as
# section 4.5 says, and the SUP-7 metrics show the switches.
#
#   v2 active (ctrl_ai, unprivileged, canary_ai_t on the secpol image)
#   nan        -> V2 rejections, SAFE; clear -> back to the AI
#   spike      -> V3 rejections (rate limit), SAFE; clear -> back to the AI
#   slow 1     -> answers 1 ms late, under D_ai: no new V1, AI RTT max >= 1 ms
#   slow 10    -> answers past D_ai: V1 timeouts, SAFE; clear -> back to the AI
#   hang       -> V1, SAFE in the same tick; model_mgr kills it, HAM restarts it
#   crash      -> SIGSEGV, HAM restarts it (new pid), back to the AI
#   open_actuator -> refused (ISO-2/ISO-3), logged by ctrl_ai
#   SUP-7: switches measured (detection -> u_safe applied by the actuator) in
#   the same tick, p50/p99 round trips printed; the plant never CRASHED
# Run as root on the target: sh /data/canary/scripts/test_ai5_faults.sh
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
fail=0
check() { if [ "$1" = 0 ]; then echo "PASS: $2"; else echo "FAIL: $2"; fail=1; fi; }
st() { cat /dev/canary/status; }
viol() { st | sed -n "s/.*viol V1=\([0-9]*\) V2=\([0-9]*\) V3=\([0-9]*\) V4=\([0-9]*\).*/\1 \2 \3 \4/p"; }
vn() { viol | awk -v i=$1 '{print $i}'; }
mode_ai() { st | grep -q "mode=AI active=v2"; }
wait_ai() { n=0; while [ $n -lt $(($1 * 4)) ]; do mode_ai && return 0; sleep 0.25; n=$((n + 1)); done; return 1; }
aipid() { pidin -F '%a %N' | awk '$2 == "ctrl_ai" {print $1}' | head -n 1; }
fault() { echo "v2 $*" > /dev/canary/fault; echo "fault: $*"; }

sh $DIR/scripts/canary_stop.sh >/dev/null
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
sleep 3
wait_ai 5; check $? "start: v2 in command"

echo "--- nan"
a=$(vn 2); fault nan; sleep 0.5
st | grep -q "mode=SAFE"; check $? "nan: ctrl_safe in command"
[ "$(vn 2)" -gt "$a" ]; check $? "nan: V2 rejections ($a -> $(vn 2))"
fault clear; wait_ai 5; check $? "nan cleared: back to the AI"

echo "--- spike"
a=$(vn 3); fault spike; sleep 0.5
[ "$(vn 3)" -gt "$a" ]; check $? "spike: V3 rejections ($a -> $(vn 3))"
fault clear; wait_ai 5; check $? "spike cleared: back to the AI"

echo "--- slow 1 (under D_ai)"
a=$(vn 1); fault slow 1; sleep 1
mode_ai; check $? "slow 1: the AI stays in command"
[ "$(vn 1)" -eq "$a" ]; check $? "slow 1: no V1 ($a -> $(vn 1))"
st | sed -n 's/.*rtt_max_us safe=[0-9.]* ai=\([0-9]*\).*/\1/p' | awk '{exit !($1 >= 1000)}'
check $? "slow 1: AI round trip max >= 1000 us"
fault clear; sleep 0.5

echo "--- slow 10 (past D_ai)"
a=$(vn 1); fault slow 10; sleep 0.3
[ "$(vn 1)" -gt "$a" ]; check $? "slow 10: V1 timeouts ($a -> $(vn 1))"
fault clear; wait_ai 8; check $? "slow cleared (or the instance restarted by HAM): back to the AI"

echo "--- hang"
p=$(aipid); a=$(vn 1); fault hang; sleep 0.3
[ "$(vn 1)" -gt "$a" ]; check $? "hang: V1 ($a -> $(vn 1))"
wait_ai 8; check $? "hang: model_mgr killed it, HAM restarted it, back to the AI"
q=$(aipid); [ -n "$q" ] && [ "$q" != "$p" ]; check $? "hang: new instance ($p -> $q)"

echo "--- crash"
p=$(aipid); fault crash; sleep 0.3
wait_ai 8; check $? "crash: HAM restarted it, back to the AI"
q=$(aipid); [ -n "$q" ] && [ "$q" != "$p" ]; check $? "crash: new instance ($p -> $q)"

echo "--- open_actuator"
sleep 1; fault open_actuator; sleep 1
slog2info -b canary_ctrl_ai 2>/dev/null | grep "open_actuator" | tail -n 1
slog2info -b canary_ctrl_ai 2>/dev/null | grep "open_actuator" | tail -n 1 | grep -q "refused: Operation not permitted"
check $? "open_actuator: refused"

echo "--- SUP-7 metrics"
st | grep -E "rtt_us p50|switch detection|switches=" | sed 's/^/  /'
st | grep "switch detection" | grep -q -v "0 measured"; check $? "SUP-7: switches measured (detection -> u_safe applied)"
st | grep "switch detection" | grep -q "max [0-9]* us (0 ticks)"; check $? "SUP-7: every measured switch applied in the detection tick (max 0 ticks)"
st | grep -q "rtt_us p50/p99/max safe=[1-9]"; check $? "SUP-7: p50/p99 round trips published"
st | grep -q "flags=.*CRASHED"; [ $? -ne 0 ]; check $? "the plant never CRASHED"
sh $DIR/scripts/canary_stop.sh >/dev/null
[ $fail -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $fail
