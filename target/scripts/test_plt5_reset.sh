#!/bin/sh
# test_plt5_reset.sh - PLT-5 on the target: the plant crashes past its
# physical limits, stays frozen, and "reset=1" on /dev/canary/config brings it
# back to its initial state with CRASHED cleared; Canary then holds it again.
#
#   1. Canary with v2 active; a kick no controller can absorb (200 N for 500 ms)
#      -> |x| > 2.4 or |theta| > pi/2: CRASHED
#   2. 1 s later: still CRASHED, state frozen (same x and theta)
#   3. echo reset=1 > /dev/canary/config -> flags OK, x and theta back near 0
#   4. 5 s later: still upright (Canary in command), never CRASHED again
#   5. a non-root writer is refused (ISO-2), a wrong value is refused (EINVAL)
# Run as root on the target: sh /data/canary/scripts/test_plt5_reset.sh
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
fail=0
check() { if [ "$1" = 0 ]; then echo "PASS: $2"; else echo "FAIL: $2"; fail=1; fi; }
plant() { grep "^plant:" /dev/canary/status; }
xth() { plant | sed -n 's/.* x=\([-+0-9.]*\) .* theta=\([-+0-9.]*\) .*/\1 \2/p'; }

sh $DIR/scripts/canary_stop.sh >/dev/null
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
sleep 3
echo "--- 1. kick 200 N for 500 ms"
echo "200 500" > /dev/canary/kick
sleep 2
plant
plant | grep -q "flags=.*CRASHED"; check $? "the plant CRASHED past its limits"
a=$(xth); sleep 1; b=$(xth)
plant | grep -q "flags=.*CRASHED"; check $? "1 s later: still CRASHED"
[ "$a" = "$b" ]; check $? "frozen: x theta unchanged ($a)"
echo "--- 3. reset=1"
echo reset=1 > /dev/canary/config; check $? "write reset=1 to /dev/canary/config"
sleep 0.2
plant
plant | grep -q "flags=.*CRASHED"; [ $? -ne 0 ]; check $? "CRASHED cleared"
xth | awk '{exit !($1 > -0.05 && $1 < 0.05 && $2 > -0.05 && $2 < 0.05)}'; check $? "back near the initial state"
sleep 5
plant
plant | grep -q "flags=.*CRASHED"; [ $? -ne 0 ]; check $? "5 s later: upright, Canary in command"
xth | awk '{exit !($2 > -0.1 && $2 < 0.1)}'; check $? "theta within 0.1 rad"
echo "--- 5. refusals"
on -u 1001:1001 sh -c 'echo reset=1 > /dev/canary/config' 2>/dev/null; [ $? -ne 0 ]; check $? "uid 1001 cannot reset the plant"
echo reset=2 > /dev/canary/config 2>/dev/null; [ $? -ne 0 ]; check $? "a wrong value is refused"
slog2info -b canary_plant_sim 2>/dev/null | grep "reset" | tail -n 1
sh $DIR/scripts/canary_stop.sh >/dev/null
[ $fail -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $fail
