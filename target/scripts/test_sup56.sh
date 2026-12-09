#!/bin/sh
# test_sup56.sh - SUP-5 / SUP-6 on the target: shadow evaluation, promotion,
# probation and rollback with the authority/blame rules (section 4.5/4.6).
#
#   start: ctrl_ai v2, v3, v4 running, no active model (ctrl_safe commands)
#   1. v3 in shadow                      -> REJECTED (twin rollouts / guilty)
#   1b. v4 in shadow, kick 22 N at +3 s -> v4 guilty: rule (c) when x leaves E
#                                           (ctrl_safe recovers, v4 would not), or
#                                           rule (b) one tick earlier: rejected
#   2. v2 in shadow, kick 22 N at +4 s   -> x leaves E, rule (c) NOT_GUILTY,
#                                           v2 still promoted (PROBATION)
#   3. v2 on probation, kicks 16 N, 22 N -> no rollback; v2 becomes STABLE
#   4. v4 in shadow                      -> promoted, v2 hot standby
#   5. v4 on probation, demo kick 16 N   -> ctrl_safe takes authority no later
#                                           than the excursion tick, v4 is found
#                                           guilty (rule (b) just before x leaves
#                                           E, or rule (c) right after, depending
#                                           on the kick's phase), ROLLBACK to v2,
#                                           v2 back in command
#   the plant never CRASHED
#
# Shadow commands go through canary_cmd until /dev/canary (MM-1/MM-2); with
# model_mgr running, DEPLOY=1 uses /dev/canary/deploy and /dev/canary/kick.
# Run as root on the target: sh /data/canary/scripts/test_sup56.sh
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
KICK=${KICK:-16}
BIG=${BIG:-22}
fail=0
check() { if [ "$1" = 0 ]; then echo "PASS: $2"; else echo "FAIL: $2"; fail=1; fi; }
stat() { $BIN/canary_stat -e 0; }
has() { $BIN/canary_stat -e 16 | grep -q -- "$1"; }
shadow() {
    if [ "${DEPLOY:-0}" = 1 ]; then echo $DIR/models/$1.cnry > /dev/canary/deploy; else $BIN/canary_cmd shadow $1 >/dev/null; fi
}
kick() {
    if [ "${DEPLOY:-0}" = 1 ]; then echo "$1" > /dev/canary/kick; else $BIN/canary_kick $1 100 >/dev/null; fi
    echo "kick $1 N"
}
# wait_for <seconds> <pattern>: poll canary_stat (with events) every 0.5 s
wait_for() {
    n=0
    while [ $n -lt $(($1 * 2)) ]; do
        has "$2" && return 0
        sleep 0.5
        n=$((n + 1))
    done
    return 1
}
show() { echo "=== $1"; $BIN/canary_stat -e ${2:-0} | grep -E "^supervisor: tick|^supervisor: probation|^supervisor: authority|^shadow:|^eval:|^events|^  t=|^plant:"; }

sh $DIR/scripts/canary_stop.sh >/dev/null
if [ "${DEPLOY:-0}" = 1 ]; then
    sh $DIR/scripts/canary_start.sh
else
    AI="v2 v3 v4" sh $DIR/scripts/canary_start.sh
fi
sleep 2
show "0. start: no active model"

echo "--- 1. v3 in shadow"
shadow v3
wait_for 15 "shadow: v3 REJECTED"; check $? "v3 rejected in shadow"
show "1. v3" 4

echo "--- 1b. v4 in shadow (ctrl_safe commands), kick $BIG N at +3 s"
shadow v4
sleep 3
kick $BIG
wait_for 3 "shadow: v4 REJECTED"; check $? "v4 rejected in shadow"
$BIN/canary_stat -e 16 | grep -E -q "REJECT    v4   (b|c) "; check $? "kick during the v4 shadow: v4 guilty by rule (b) or (c)"
show "1b. v4" 4
sleep 4

echo "--- 2. v2 in shadow, kick $BIG N at +4 s"
shadow v2
sleep 4
kick $BIG
wait_for 3 "VERDICT   v2   rule (c): NOT_GUILTY"; check $? "kick during the v2 shadow: rule (c) NOT_GUILTY"
wait_for 15 "active=v2 (PROBATION)"; check $? "v2 promoted after its shadow window (PROBATION)"
show "2. v2 promoted" 6
wait_for 5 "mode=PROBATION"; check $? "v2 commands on probation after the recovery hysteresis"

echo "--- 3. v2 on probation: kicks $KICK N and $BIG N"
kick $KICK
sleep 3
kick $BIG
sleep 5
stat | grep -q "rollbacks=0"; check $? "no rollback of v2 on probation (not guilty)"
show "3. v2 on probation after both kicks" 6
wait_for 20 "active=v2 (STABLE)"; check $? "v2 passed probation (STABLE)"
wait_for 5 "mode=AI"; check $? "v2 commands (AI)"

echo "--- 4. v4 in shadow"
shadow v4
wait_for 15 "active=v4 (PROBATION) standby=v2"; check $? "v4 promoted, v2 in hot standby"
wait_for 3 "mode=PROBATION"; check $? "v4 commands on probation"
show "4. v4 promoted" 4

echo "--- 5. demo kick $KICK N with v4 on probation"
kick $KICK
wait_for 3 "ROLLBACK  v4"; check $? "v4 rolled back"
$BIN/canary_stat -e 16 | grep -E -q "ROLLBACK  v4   (a|b|c) "; check $? "v4 rolled back for a guilty violation (rule a, b or c)"
stat | grep -q "active=v2 (STABLE) standby=-"; check $? "v2 is the active model again"
show "5. after the kick" 10
$BIN/canary_stat -e 16 | awk '{for (i = 1; i < NF; i++) if ($i == "tick") t = $(i + 1)}
    /PROMOTE +v4/ {p = 1} p && /SAFE +v4/ && sf == "" {sf = t} p && /EXCURSION/ && ex == "" {ex = t}
    END {print "  v4: SAFE at tick " sf ", x left E at tick " ex; exit !(sf != "" && ex != "" && sf + 0 <= ex + 0)}'
check $? "ctrl_safe took authority no later than the excursion tick"
wait_for 8 "mode=AI"; check $? "v2 back in command after the recovery hysteresis"
$BIN/canary_stat -e 0 | grep -q CRASHED; [ $? -ne 0 ]; check $? "plant never CRASHED"

echo "--- slog2 (supervisor)"
slog2info -b canary_supervisor 2>/dev/null | grep -E "PROMOTED|ROLLBACK|REJECTED|rule \(c\)|STABLE|-> SAFE|-> AI|SHADOW" | tail -n 30
show "final" 16
# STATFILE=<path>: keep the full status and events for batch runs (scripts/sup56_batch.sh)
[ -n "$STATFILE" ] && $BIN/canary_stat -e 16 > "$STATFILE"
sh $DIR/scripts/canary_stop.sh >/dev/null
[ $fail -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $fail
