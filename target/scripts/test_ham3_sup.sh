#!/bin/sh
# test_ham3_sup.sh - HAM-3 (HAM restarts the supervisor) and MM-4 (/dev/canary
# requests at a fixed priority) on the target.
#
#   start: v2 active (AI=v2 SUP_ARGS="-a v2"), model_mgr, HAM
#   1. MM-4: requests written from a shell at prio 10 are served at
#      prio.model_mgr (30f), not at the client's 10: after a read, and while a
#      deploy is in progress
#   2. HAM-3: kill -9 of the supervisor -> HAM restarts it (new pid, "-R") in
#      well under a second, with no model active: mode SAFE, ctrl_safe
#      commands; the plant never CRASHED and its stale gap is reported;
#      a supervisor-lost black box dump is written
#   3. a model earns its place again: deploy v2 -> SHADOW -> PROMOTE
#   4. a second kill -9 is restarted too (the action is re-armed)
#   5. a clean exit (SIGTERM) is not a death: HAM does not restart it
#
# Run as root on the target: sh /data/canary/scripts/test_ham3_sup.sh
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
fail=0
check() { if [ "$1" = 0 ]; then echo "PASS: $2"; else echo "FAIL: $2"; fail=1; fi; }
st() { cat /dev/canary/status; }
count() { st | sed -n "s/.*$1=\([0-9]*\).*/\1/p" | head -n 1; }
# pid of a process by name; pidin can come back empty while another process
# exits during its walk of /proc, so try a few times
pidof1() {
    for i in 1 2 3 4 5; do
        q=$(pidin -p $1 -F '%a' 2>/dev/null | grep -v -i pid | head -n 1 | tr -d ' ')
        [ -n "$q" ] && { echo $q; return 0; }
        sleep 0.02
    done
}
mmprio() { pidin -p model_mgr 2>/dev/null | awk '$2 == 1 {print $4}'; }
wait_for() {
    n=0
    while [ $n -lt $(($1 * 2)) ]; do
        st | grep -q -- "$2" && return 0
        sleep 0.5
        n=$((n + 1))
    done
    return 1
}
# new_sup <old pid>: wait up to 2 s for a supervisor with another pid; prints "<pid> <ms>"
new_sup() {
    ms=0
    while [ $ms -lt 2000 ]; do
        p=$(pidof1 supervisor)
        if [ -n "$p" ] && [ "$p" != "$1" ]; then echo "$p $ms"; return 0; fi
        sleep 0.05
        ms=$((ms + 50))
    done
    echo "- $ms"
    return 1
}

sh $DIR/scripts/canary_stop.sh >/dev/null
rm -f $DIR/bb/*supervisor-lost.bin
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
sleep 3
st | grep -q "mode=AI active=v2"; check $? "v2 commands"

echo "--- 1. MM-4: /dev/canary at a fixed priority"
on -p 10 cat /dev/canary/status >/dev/null
p=$(mmprio); echo "model_mgr request thread after a read from prio 10: $p"
[ "$p" = "30f" ]; check $? "a request from prio 10 is served at 30f"
(on -p 10 sh -c "echo $DIR/models/v3.cnry > /dev/canary/deploy" 2>/dev/null) &
seen=""
for i in 1 2 3 4 5 6 7 8 9 10; do sleep 0.1; seen="$seen $(mmprio)"; done
wait
echo "model_mgr request thread during a deploy from prio 10:$seen"
echo "$seen" | tr ' ' '\n' | grep -v '^$' | grep -v -q '^30f$'; [ $? -ne 0 ]; check $? "always 30f while it serves the deploy"
wait_for 20 "REJECT    v3"; check $? "v3 rejected in shadow as usual (the deploy itself still works)"

echo "--- 2. HAM-3: kill -9 the supervisor"
slog2info -b canary_supervisor 2>/dev/null | grep -q "HAM watches canary_supervisor"; check $? "the supervisor is attached to HAM"
s0=$(pidof1 supervisor); st0=$(count stale_ticks)
[ -n "$s0" ]; check $? "supervisor pid found ($s0)"
kill -9 $s0
set -- $(new_sup $s0); s1=$1; ms=$2
echo "supervisor $s0 killed; new pid $s1 seen after <= $ms ms"
[ "$s1" != "-" ]; check $? "HAM restarted the supervisor ($s0 -> $s1)"
pidin -p supervisor arg 2>/dev/null | grep -q -- " -R"; check $? "restarted with -R"
sleep 2
st | grep -E "^plant:|^supervisor: tick"
st | grep -q "mode=SAFE active=-"; check $? "restarted with no model active: mode SAFE, ctrl_safe commands"
st1=$(count stale_ticks)
echo "plant stale ticks during the restart: $((st1 - st0))"
slog2info -b canary_supervisor 2>/dev/null | grep -q "restarted by HAM"; check $? "slog2: restarted by HAM"
sleep 3
st | grep -q "flags=OK"; check $? "plant upright and commanded (flags=OK) 5 s after the kill"
ls $DIR/bb/ | grep -q "supervisor-lost.bin"; check $? "supervisor-lost dump written"
ls $DIR/bb/ | grep "supervisor-lost"

echo "--- 3. v2 earns its place again"
echo $DIR/models/v2.cnry > /dev/canary/deploy
wait_for 25 "PROMOTE   v2"; check $? "v2 deployed again: shadow, then PROMOTE"
wait_for 3 "mode=PROBATION active=v2"; check $? "v2 commands on probation"

echo "--- 4. kill -9 again"
s1=$(pidof1 supervisor)
kill -9 $s1
set -- $(new_sup $s1); s2=$1; ms=$2
echo "supervisor $s1 killed; new pid $s2 seen after <= $ms ms"
[ "$s2" != "-" ]; check $? "restarted again ($s1 -> $s2): the action was re-armed"
sleep 2
st | grep -q "mode=SAFE active=-"; check $? "SAFE again, no model active"

echo "--- 5. SIGTERM is a clean exit"
slay -f -15 supervisor >/dev/null 2>&1
sleep 1.5
p=$(pidof1 supervisor)
[ -z "$p" ]; check $? "no supervisor after SIGTERM: HAM did not restart it"
slog2info -b canary_supervisor 2>/dev/null | grep -q "HAM no longer watches canary_supervisor"; check $? "it detached from HAM before exiting"
st | grep -q CRASHED; [ $? -ne 0 ] || echo "(the plant fell after the clean stop, as expected with nothing commanding it)"

echo "--- slog2 (supervisor: HAM, restart)"
slog2info -b canary_supervisor 2>/dev/null | grep -E "HAM watches canary_supervisor|restarted by HAM|HAM still watches|no longer watches|started, active" | tail -n 8
echo "--- ham.log"
tail -n 6 $DIR/log/ham.log
sh $DIR/scripts/canary_stop.sh >/dev/null
[ $fail -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $fail
