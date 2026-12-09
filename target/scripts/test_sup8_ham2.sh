#!/bin/sh
# test_sup8_ham2.sh - SUP-8 (reconnection) and HAM-2 (HAM -> supervisor pulse).
#
#   start: v2 active (AI=v2 SUP_ARGS="-a v2"), model_mgr, HAM
#   1. HAM-2 armed: the supervisor added its notify-pulse conditions to canary_ai_v2
#   2. crash (echo "v2 crash" > /dev/canary/fault): SAFE in that tick, HAM restarts
#      the instance, HAM pulse (death) in the events, the eval thread re-opens
#      canary/ai/v2 by itself (SUP-8), v2 is validated again and commands
#   3. hang (echo "v2 hang"): SAFE in that tick; after ham.hang_kill_v1 blamed
#      timeouts the supervisor asks model_mgr to kill it (HANG event); HAM's
#      death pulse, restart, reconnect, back to v2: the notification still
#      works on the restarted instance
#   4. a second crash still produces a HAM event (re-armed again)
#   the plant never CRASHED
#
# Run as root on the target: sh /data/canary/scripts/test_sup8_ham2.sh
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
fail=0
check() { if [ "$1" = 0 ]; then echo "PASS: $2"; else echo "FAIL: $2"; fail=1; fi; }
st() { cat /dev/canary/status; }
count() { st | sed -n "s/.*$1=\([0-9]*\).*/\1/p" | head -n 1; }
aipid() { pidin -p ctrl_ai -F '%a' 2>/dev/null | grep -v -i pid | head -n 1 | tr -d ' '; }
wait_for() {
    n=0
    while [ $n -lt $(($1 * 2)) ]; do
        st | grep -q -- "$2" && return 0
        sleep 0.5
        n=$((n + 1))
    done
    return 1
}

sh $DIR/scripts/canary_stop.sh >/dev/null
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
sleep 3
slog2info -b canary_supervisor 2>/dev/null | grep -q "HAM will notify the death of canary_ai_v2"
check $? "1. HAM-2 notification armed on canary_ai_v2"
st | grep -q "mode=AI active=v2"; check $? "v2 commands"

echo "--- 2. crash"
p0=$(aipid); r0=$(count reopens); h0=$(count ham_events)
echo "v2 crash" > /dev/canary/fault
wait_for 5 "RECONNECT v2"; check $? "the eval thread re-opened canary/ai/v2 (SUP-8)"
p1=$(aipid)
[ -n "$p1" ] && [ "$p1" != "$p0" ]; check $? "HAM restarted v2 ($p0 -> $p1)"
[ "$(count ham_events)" -gt "$h0" ]; check $? "HAM-2: death pulse received (ham_events $h0 -> $(count ham_events))"
st | grep -q "HAM       v2"; check $? "HAM event in the events ring"
wait_for 5 "mode=AI active=v2"; check $? "v2 validated again and back in command"
st | grep -E "^supervisor: tick|reopens|^  t=" | tail -n 8

echo "--- 3. hang"
sleep 2 # let the eval thread re-arm the notification on the new entity
h1=$(count ham_events)
echo "v2 hang" > /dev/canary/fault
sleep 0.5
st | grep -q "mode=SAFE"; check $? "SAFE right after the hang"
wait_for 5 "mode=AI active=v2"; check $? "after kill + restart, v2 back in command"
h2=$(count ham_events)
[ "$h2" -gt "$h1" ]; check $? "HAM-2 death pulse after the hung instance was killed ($h1 -> $h2)"
st | grep -q "HANG      v2"; check $? "HANG event (kill request) in the events ring"
st | grep -E "^  t=" | tail -n 8

echo "--- 4. crash again"
sleep 2
h3=$(count ham_events)
echo "v2 crash" > /dev/canary/fault
wait_for 6 "mode=AI active=v2"; check $? "v2 back after the second crash"
[ "$(count ham_events)" -gt "$h3" ]; check $? "notification re-armed: HAM event on the second crash too"
st | grep -q CRASHED; [ $? -ne 0 ]; check $? "plant never CRASHED"

echo "--- final status"
st
echo "--- slog2 (supervisor: HAM, reconnect)"
slog2info -b canary_supervisor 2>/dev/null | grep -E "HAM|re-opened|lost|-> SAFE|-> AI" | tail -n 20
echo "--- ham.log"
tail -n 8 $DIR/log/ham.log
sh $DIR/scripts/canary_stop.sh >/dev/null
[ $fail -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $fail
