#!/bin/sh
# test_iso1.sh - ISO-1: isolation of ctrl_ai.
#   1. ctrl_ai -T: the real start-up sequence (limits, HAM, drop, model, seal),
#      then probes from inside: identity, root, priority, physical memory,
#      spawn, /dev/canary, limits, new files, fds
#      (run through canary_exec, the path HAM's restart line takes)
#   1b. the same self-test started as uid 1001 (model_mgr's spawn path)
#   1c. started as root directly: only 'never ran as root' fails, the internal
#      drop still isolates it (defence in depth)
#   3. procnto -P 21; model_mgr raises a new instance 15 -> 20 (SchedSet);
#      a hung shadow serving the eval thread (prio 25) stays at 20 (fixed-priority
#      channel: no priority inheritance, QNX-3)
#   2. a running instance (spawned by model_mgr as 1001): uid/prio, fds (no HAM
#      connection), abilities, rlimits; a HAM restart after SEGV (run as root
#      by HAM) comes back isolated; the supervisor flies it again
#   5. ISO-3 (only when a security policy is in force): the AI runs as
#      canary_ai_t, open_actuator's connection is refused by secpol and
#      secpolgenerate logs it
#   4. ISO-2: as the AI's uid, every message to a trusted server ends in
#      EPERM, whether it was connected with name_open or a direct ConnectAttach;
#      /dev/canary cannot be opened, and
#      the open_actuator fault of the running v2 is DENIED and logged
# Run as root on the target: sh /data/canary/scripts/test_iso1.sh
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
fail=0
check() { if [ "$1" = 0 ]; then echo "PASS: $2"; else echo "FAIL: $2"; fail=1; fi; }
# pidin -p comes back empty once in a while during these tests (never at rest):
# retry for up to 2 s and leave pidin's stderr in the output when it did
aipid() {
    for i in 1 2 3 4 5 6 7 8 9 10; do
        o=$(pidin -p ctrl_ai -F '%a' 2>/tmp/canary_aipid.err | grep -v -i pid | head -n 1 | tr -d ' ')
        if [ -n "$o" ]; then
            [ $i -gt 1 ] && echo "(pidin listed ctrl_ai at try $i)" >&2
            echo $o
            return 0
        fi
        sleep 0.2
    done
    echo "(pidin did not list ctrl_ai in 2 s: $(cat /tmp/canary_aipid.err))" >&2
}
# ISO-3: is a security policy in force (image built with --secpol)? Under a
# policy, abilities belong to the security type, not to uid 0: an unrestricted
# type keeps setuid after dropping to 1001, so the AI must run as canary_ai_t.
POLICY=0; secpol -Q 2>/dev/null | grep -q "policy id" && POLICY=1
if [ $POLICY = 1 ]; then T="-T canary_ai_t"; echo "security policy in force: the AI runs as canary_ai_t"; else T=""; echo "no security policy"; fi

sh $DIR/scripts/canary_stop.sh >/dev/null
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
echo "=== 1. self-test (ctrl_ai -T)"
# the path HAM's restart line takes: canary_exec sets 1001, groups, limits, then exec
EXEC="$BIN/canary_exec -t canary_ai_t -u 1001:1001 -a 32 -n 4 -c"
$EXEC $BIN/ctrl_ai -T -m $DIR/models/v2.cnry -n isotest 2>&1
check $? "ctrl_ai -T through canary_exec (HAM's restart path): no FAIL line, never root"
echo "=== 1b. self-test started as uid 1001"
on $T -u 1001:1001 $BIN/ctrl_ai -T -m $DIR/models/v2.cnry -n isotest2 2>&1 | grep -E "PASS|FAIL|GAP"
on $T -u 1001:1001 $BIN/ctrl_ai -T -m $DIR/models/v2.cnry -n isotest2 >/dev/null 2>&1
check $? "ctrl_ai -T as 1001: no FAIL line"
echo "=== 1c. fallback: started as root directly, ctrl_ai drops by itself"
$BIN/ctrl_ai -T -m $DIR/models/v2.cnry -n isotest3 > /data/var/tmp/iso1c.txt 2>&1
grep -E "FAIL|cannot run" /data/var/tmp/iso1c.txt
if [ $POLICY = 1 ]; then
    # root's type (unrestricted) keeps setuid after the drop: ctrl_ai sees that
    # root can come back and refuses to run (fail closed)
    grep -q "cannot run unprivileged.*root can be regained" /data/var/tmp/iso1c.txt
    check $? "root start under a policy, outside canary_ai_t: ctrl_ai refuses to run (root could come back)"
else
    [ "$(grep -c FAIL /data/var/tmp/iso1c.txt)" = 1 ] && grep -q "FAIL: never ran as root" /data/var/tmp/iso1c.txt
    check $? "root start: the only FAIL is 'never ran as root'; the internal drop isolates it anyway"
fi

echo "=== 2. running instance"
sleep 2
p=$(aipid)
pidin -p $p -F "%a %b %p %N %U %V"
pidin -p $p -F "%a %U %V" | grep -q "1001 *1001"; check $? "uid/gid 1001/1001"
pidin -p $p -F "%a %p" | grep -q "20f"; check $? "prio 20 FIFO"
echo "--- fds"; pidin -p $p fds
pidin -p $p fds | grep -q "0 .* r- .*/dev/null"; check $? "fd 0 is /dev/null read-only"
pidin -p $p fds | grep -q "/dev/canary"; [ $? -ne 0 ]; check $? "no /dev/canary fd"
pidin -p $p fds | grep -q "/proc/ham"; [ $? -ne 0 ]; check $? "no HAM connection (model_mgr watches it from outside)"
echo "--- abilities (first lines)"; pidin -p $p abilities | head -12
echo "--- rlimits"; pidin -p $p rlimits | grep -E "Core|Virtual|Open file"
sleep 3
$BIN/canary_stat -e 0 | grep -q "mode=AI active=v2"; check $? "the supervisor flies the isolated v2"
slog2info -b canary_ctrl_ai 2>/dev/null | tail -n 3
echo "--- HAM restart (SEGV)"
kill -SEGV $p
sleep 4
q=$(aipid)
[ -n "$q" ] && [ "$q" != "$p" ]; check $? "HAM restarted v2 ($p -> $q)"
pidin -p $q -F "%a %U %V" | grep -q "1001 *1001"; check $? "the restarted instance is unprivileged too"
[ $POLICY = 1 ] && { pidin -p $q -F "%a %_" | grep -q canary_ai_t; check $? "the HAM-restarted instance has security type canary_ai_t (canary_exec -t)"; }
slog2info -b canary_model_mgr | grep "HAM watches canary_ai_v2" | tail -n 1 | grep -q "restart: $BIN/canary_exec -t canary_ai_t -u 1001:1001"
check $? "HAM's restart line goes through canary_exec -t canary_ai_t -u 1001:1001"
slog2info -b canary_ctrl_ai | grep "v2 running as uid" | tail -n 1 | grep -q "spawned unprivileged"
check $? "the HAM-restarted instance never ran as root (no drop needed)"
pidin -p $q rlimits | grep -q "Open file descriptors *3 : 3"; check $? "the restarted instance is sealed too (NOFILE 3)"
pidin -p $q fds | grep -q "/proc/ham"; [ $? -ne 0 ]; check $? "no HAM connection in the restarted instance"
sleep 2
$BIN/canary_stat -e 0 | grep -q "mode=AI active=v2"; check $? "back on v2 after the restart"
echo "=== 3. priorities (procnto -P 21, SchedSet, fixed-priority channel)"
pidin -p 1 arg 2>/dev/null | tail -n 1
pidin -p 1 arg 2>/dev/null | grep -q -- "-P *21"; check $? "procnto runs with -P 21 (unprivileged range 1..20)"
echo $DIR/models/v4.cnry > /dev/canary/deploy
# the write returns once v4 is spawned and raised; pidin can still come back
# empty once in a while, so retry, then fall back to model_mgr's own log line
v4=
for i in 1 2 3 4 5; do
    v4=$(pidin -p ctrl_ai -F '%a %N %U' 2>/tmp/canary_aipid.err | grep ctrl_ai | grep -v " $q " | awk '{print $1}' | grep -v "^$q$" | head -n 1)
    [ -n "$v4" ] && break
    sleep 0.1
done
slog2info -b canary_model_mgr | grep -E "v4 (raised|warm)|spawned ctrl_ai v4" | tail -n 3
[ -z "$v4" ] && { v4=$(slog2info -b canary_model_mgr | sed -n 's/.*spawned ctrl_ai v4 (pid \([0-9]*\),.*/\1/p' | tail -n 1); echo "(pidin did not list v4: pid $v4 from model_mgr's log; pidin: $(cat /tmp/canary_aipid.err))"; }
[ -n "$v4" ]; check $? "the deployed v4 instance was found"
pidin -p $v4 -F "%a %b %p %N %U %V"
pidin -p $v4 -F "%a %p %U" | grep -q "20f *1001"; check $? "model_mgr (root) raised the new 1001 instance from 15 to 20 with SchedSet"
sleep 1
kill -USR1 $v4 # the shadow hangs inside the eval thread's next request (sent at prio 25)
sleep 0.5
pidin -p $v4 -F "%a %b %p %N %J"
pidin -p $v4 -F "%a %p" | grep -q "20f"; check $? "a hung instance serving a prio-25 request stays at 20 (_NTO_CHF_FIXED_PRIORITY, no inheritance)"
kill -USR2 $v4
echo "=== 4. ISO-2: every server accepts only its legitimate clients (the kernel's view of the sender)"
$BIN/canary_isoprobe
check $? "as the AI's uid: every message to actuator, plant, ctrl_safe and supervisor (after name_open or a direct ConnectAttach) ends in EPERM"
on -u 1001:1001 cat /dev/canary/status >/dev/null 2>&1; [ $? -ne 0 ]; check $? "as the AI's uid: /dev/canary/status cannot be opened"
on -u 1001:1001 sh -c 'echo 16 > /dev/canary/kick' 2>/dev/null; [ $? -ne 0 ]; check $? "as the AI's uid: /dev/canary/kick cannot be opened"
sleep 1
echo "v2 open_actuator" > /dev/canary/fault
sleep 1
slog2info -b canary_ctrl_ai 2>/dev/null | grep "open_actuator" | tail -n 1
slog2info -b canary_actuator_drv 2>/dev/null | grep "ISO-2" | tail -n 1
slog2info -b canary_ctrl_ai 2>/dev/null | grep "open_actuator" | tail -n 1 | grep -q "refused: Operation not permitted"
check $? "open_actuator fault: the running v2 is DENIED (its command gets EPERM), logged by ctrl_ai"
slog2info -b canary_actuator_drv 2>/dev/null | grep -q "refused pid .*not a legitimate client (ISO-2)"
check $? "actuator_drv logged the refused client(s)"
if [ $POLICY = 1 ]; then
    echo "=== 5. ISO-3: security policy (canary_ai_t restricted to image/secpol/canary.pol)"
    q=$(aipid)
    pidin -p $q -F "%a %_ %U %N"
    pidin -p $q -F "%a %_ %U" | grep -q "canary_ai_t *1001"; check $? "the running AI (pid $q) has security type canary_ai_t, uid 1001"
    slog2info -b canary_ctrl_ai 2>/dev/null | grep "open_actuator" | tail -n 1 | grep -q "name_open(canary/actuator) refused: Operation not permitted"
    check $? "open_actuator: the connection itself is refused (name_open fails), not only the message"
    grep "pid:$q type:canary_ai_t" /dev/secpolgenerate/errors | grep "channel_connect" | tail -n 1
    grep "pid:$q type:canary_ai_t" /dev/secpolgenerate/errors | grep -q "failed to use ability channel_connect:user_root_t"
    check $? "secpolgenerate logged the refused channel_connect of the AI"
    grep "type:canary_ai_t" /dev/secpolgenerate/errors | grep -q "failed to use ability setuid:0"
    check $? "secpolgenerate logged the AI's refused setuid(0) (ctrl_ai's own check that root cannot come back)"
fi
$BIN/canary_stat -e 0 | grep -q "mode=AI active=v2"; check $? "the supervisor still flies v2 (its own calls are accepted)"
sh $DIR/scripts/canary_stop.sh >/dev/null
[ $fail -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $fail
