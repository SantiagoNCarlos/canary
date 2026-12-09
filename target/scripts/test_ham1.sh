#!/bin/sh
# test_ham1.sh - HAM-1: a crashed or hung ctrl_ai comes back by itself.
#
# model_mgr spawns the instance unprivileged and attaches it to HAM by pid with
# a restart action; the instance never talks to HAM (ISO-1).
#   1. start v2 as the active model (AI=v2 SUP_ARGS="-a v2"), HAM first
#   2. crash (kill -SEGV): HAM sees the death and restarts it (new pid, still
#      uid 1001), the supervisor re-opens canary/ai/v2, v2 flies again
#   3. hang (SIGUSR1): the supervisor switches to ctrl_safe in that tick; after
#      ham.hang_kill_v1 blamed timeouts in a row it asks model_mgr to kill the
#      instance; HAM restarts it; back to v2
#   4. the plant never CRASHED
# Prints the recovery timeline of each case (slog2 time stamps).
# Run as root on the target: sh /data/canary/scripts/test_ham1.sh
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
fail=0
check() { if [ "$1" = 0 ]; then echo "PASS: $2"; else echo "FAIL: $2"; fail=1; fi; }
aipid() { pidin -p ctrl_ai -F '%a' 2>/dev/null | grep -v -i pid | head -n 1 | tr -d ' '; }
mode() { $BIN/canary_stat -e 0 2>/dev/null | sed -n 's/.*mode=\([A-Z_]*\).*/\1/p' | head -n 1; }
wait_mode() { n=0; while [ $n -lt $(($1 * 10)) ]; do [ "$(mode)" = "$2" ] && return 0; sleep 0.1; n=$((n + 1)); done; return 1; }
timeline() {
    slog2info 2>/dev/null | grep -E "canary_(supervisor|model_mgr|ctrl_ai)" |
        grep -E "$1" | grep -v "V1 blamed" | grep -E "SAFE|hung|SIGKILL|re-opened|-> AI|dropped from root|lost|HAM-2" | tail -n 8 |
        sed 's/^\([A-Za-z]* [0-9]* [0-9:.]*\).* 0  /\1  /'
}

sh $DIR/scripts/canary_stop.sh >/dev/null
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
sleep 3
p0=$(aipid)
echo "ctrl_ai v2 pid $p0, mode $(mode)"
pidin -p $p0 -F "%a %U %V" | grep -q "1001 *1001"; check $? "v2 spawned unprivileged (uid 1001)"
[ -d /proc/ham/canary_ai_v2 ]; check $? "entity canary_ai_v2 in /proc/ham (attached by model_mgr)"
pidin -p $p0 fds | grep -q "/proc/ham"; [ $? -ne 0 ]; check $? "the instance holds no HAM connection"

echo "--- 2. crash: kill -SEGV $p0"
kill -SEGV $p0
sleep 3
p1=$(aipid)
echo "after the crash: pid $p1, mode $(mode)"
[ -n "$p1" ] && [ "$p1" != "$p0" ]; check $? "HAM restarted ctrl_ai after the crash ($p0 -> $p1)"
pidin -p $p1 -F "%a %U %V" | grep -q "1001 *1001"; check $? "the restarted instance runs as uid 1001"
wait_mode 5 AI; check $? "supervisor back on v2 after the restart"
timeline "."

echo "--- 3. hang: kill -USR1 $p1"
kill -USR1 $p1
sleep 0.3
m=$(mode)
echo "0.3 s after the hang: mode $m"
[ "$m" != "AI" ]; check $? "supervisor left the hung v2"
i=0
p2=$p1
while [ $i -lt 40 ]; do
    sleep 0.1
    p2=$(aipid)
    [ -n "$p2" ] && [ "$p2" != "$p1" ] && break
    i=$((i + 1))
done
echo "new pid $p2 within $(( (i + 4) * 100 )) ms of the hang"
[ -n "$p2" ] && [ "$p2" != "$p1" ]; check $? "model_mgr killed the hung v2 and HAM restarted it ($p1 -> $p2)"
wait_mode 5 AI; check $? "supervisor back on v2 after the second restart"
timeline "."

$BIN/canary_stat -e 0 | grep -q CRASHED; [ $? -ne 0 ]; check $? "plant never CRASHED"
echo "--- ham.log (tail)"
tail -n 6 $DIR/log/ham.log
$BIN/canary_stat -e 0 | grep -E "^supervisor: tick|reopens|ham_events"
sh $DIR/scripts/canary_stop.sh >/dev/null
[ $fail -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $fail
