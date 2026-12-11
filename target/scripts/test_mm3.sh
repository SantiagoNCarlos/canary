#!/bin/sh
# test_mm3.sh - MM-3: instances without a role are terminated cleanly.
#
#   start: v2 active (spawned by model_mgr -s)
#   1. deploy v3 -> rejected in shadow -> its process ends, its HAM entity goes
#   2. deploy v4 -> promoted, v2 hot standby: both kept (2 instances)
#   3. manual rollback -> v4 rolled back -> v4 terminated; v2 active
#   4. deploy v4 again -> promoted -> demo kick -> rolled back -> terminated
#   at every step: at most 3 ctrl_ai, each one active/standby/shadow; at the end
#   only v2 runs and the only model entity in /proc/ham is canary_ai_v2; the plant never CRASHED
# Run as root on the target: sh /data/canary/scripts/test_mm3.sh
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
fail=0
check() { if [ "$1" = 0 ]; then echo "PASS: $2"; else echo "FAIL: $2"; fail=1; fi; }
st() { cat /dev/canary/status; }
wait_for() { n=0; while [ $n -lt $(($1 * 2)) ]; do st | grep -q -- "$2" && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
instances() { for p in $(pidin -p ctrl_ai -F '%a' 2>/dev/null | grep -v -i pid); do echo "$(tr '\0' ' ' < /proc/$p/cmdline)" | sed -n 's/.* -n \([^ ]*\).*/\1/p'; done | sort | tr '\n' ' '; }
n_inst() { pidin -p ctrl_ai -F '%a' 2>/dev/null | grep -v -i pid | wc -l | tr -d ' '; }
show() { echo "  instances: [$(instances)]  ham: [$(ls /proc/ham 2>/dev/null | grep canary | tr '\n' ' ')]"; }
gone() { # gone <ver> <seconds>: no process and no HAM entity for <ver>
    n=0
    while [ $n -lt $(($2 * 2)) ]; do
        instances | grep -q -w "$1" || { [ -e /proc/ham/canary_ai_$1 ] || return 0; }
        sleep 0.5
        n=$((n + 1))
    done
    return 1
}

sh $DIR/scripts/canary_stop.sh >/dev/null
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
sleep 2
show

echo "--- 1. deploy v3"
echo $DIR/models/v3.cnry > /dev/canary/deploy
show
wait_for 15 "shadow: v3 REJECTED"; check $? "v3 rejected in shadow"
gone v3 4; check $? "v3 terminated and detached from HAM after its rejection"
show

echo "--- 2. deploy v4"
echo $DIR/models/v4.cnry > /dev/canary/deploy
wait_for 15 "active=v4 (PROBATION) standby=v2"; check $? "v4 promoted, v2 hot standby"
sleep 2
[ "$(instances)" = "v2 v4 " ]; check $? "v2 (standby) and v4 (active) kept: [$(instances)]"

echo "--- 3. manual rollback"
echo 1 > /dev/canary/rollback
wait_for 3 "active=v2 (STABLE)"; check $? "rolled back to v2"
gone v4 4; check $? "v4 terminated after the rollback"
show

echo "--- 4. deploy v4 again, demo kick"
echo $DIR/models/v4.cnry > /dev/canary/deploy
wait_for 15 "active=v4 (PROBATION) standby=v2"; check $? "v4 promoted again (fresh instance)"
sleep 1
echo 16 > /dev/canary/kick
wait_for 3 "ROLLBACK  v4"; check $? "v4 rolled back after the kick"
gone v4 4; check $? "v4 terminated after the second rollback"
show

[ "$(instances)" = "v2 " ]; check $? "only v2 runs at the end"
[ "$(ls /proc/ham | grep canary_ai_ | tr '\n' ' ')" = "canary_ai_v2 " ]; check $? "of the models, HAM watches only canary_ai_v2 (canary_supervisor is the supervisor, HAM-3)"
[ "$(n_inst)" -le 3 ]; check $? "never more than 3 instances (now $(n_inst))"
st | grep -q CRASHED; [ $? -ne 0 ]; check $? "plant never CRASHED"
echo "--- model_mgr log"
slog2info -b canary_model_mgr | grep -E "no role|SIGKILL|spawned" | tail -n 8
sh $DIR/scripts/canary_stop.sh >/dev/null
[ $fail -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $fail
