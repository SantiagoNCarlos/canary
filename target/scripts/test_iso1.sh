#!/bin/sh
# test_iso1.sh - ISO-1: isolation of ctrl_ai.
#   1. ctrl_ai -T: the real start-up sequence (limits, HAM, drop, model, seal),
#      then probes from inside: identity, root, priority, physical memory,
#      spawn, /dev/canary, limits, new files, fds
#   1b. the same self-test started as uid 1001 (model_mgr's spawn path)
#   2. a running instance (spawned by model_mgr as 1001): uid/prio, fds (no HAM
#      connection), abilities, rlimits; a HAM restart after SEGV (run as root
#      by HAM) comes back isolated; the supervisor flies it again
# Run as root on the target: sh /data/canary/scripts/test_iso1.sh
#
# Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
fail=0
check() { if [ "$1" = 0 ]; then echo "PASS: $2"; else echo "FAIL: $2"; fail=1; fi; }
aipid() { pidin -p ctrl_ai -F '%a' 2>/dev/null | grep -v -i pid | head -n 1 | tr -d ' '; }

sh $DIR/scripts/canary_stop.sh >/dev/null
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
echo "=== 1. self-test (ctrl_ai -T)"
LD_LIBRARY_PATH=$DIR/lib $BIN/ctrl_ai -T -m $DIR/models/v2.cnry -n isotest 2>&1
check $? "ctrl_ai -T: no FAIL line"
echo "=== 1b. self-test started as uid 1001"
on -u 1001:1001 $BIN/ctrl_ai -T -m $DIR/models/v2.cnry -n isotest2 2>&1 | grep -E "PASS|FAIL|GAP"
on -u 1001:1001 $BIN/ctrl_ai -T -m $DIR/models/v2.cnry -n isotest2 >/dev/null 2>&1
check $? "ctrl_ai -T as 1001: no FAIL line"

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
pidin -p $q rlimits | grep -q "Open file descriptors *3 : 3"; check $? "the restarted instance is sealed too (NOFILE 3)"
pidin -p $q fds | grep -q "/proc/ham"; [ $? -ne 0 ]; check $? "no HAM connection in the restarted instance"
sleep 2
$BIN/canary_stat -e 0 | grep -q "mode=AI active=v2"; check $? "back on v2 after the restart"
sh $DIR/scripts/canary_stop.sh >/dev/null
[ $fail -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $fail
