#!/bin/sh
# test_review.sh - reproducers of the code review findings (code quality
# block, docs/evidence/2026-12-02_code_review.md). Each part fails on the code
# before its fix and passes after it.
#
#   R2  a model promoted while the active one is still on probation: v4 is
#       promoted, then v5 (a copy of v2) is deployed. v5 must wait until v4 is
#       STABLE, and v4 (not the reaped v2) must be its standby.
#   R1a an AI server that never replies (hostile_ai: _NTO_CHF_UNBLOCK channel,
#       unblock pulses ignored) holds the eval thread for ever. It must be
#       killed, the shadow rejected, and the next deploy evaluated as usual.
#   R1b the same server holding model_mgr's warm-up requests (it answers
#       none): /dev/canary must keep answering. (The review also expected a
#       server that never answers name_open()'s connect to hold model_mgr; it
#       does not: name_open() of a local name returned at once on QNX 8.0.)
#   R8  a model outside $DIR/models is refused.
# Run as root on the target: sh /data/canary/scripts/test_review.sh [R2|R1a|R1b|R8]...
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
M=$DIR/models
HD=$DIR/log/hostile
fail=0
check() { if [ "$1" = 0 ]; then echo "PASS: $2"; else echo "FAIL: $2"; fail=1; fi; }
# reads of /dev/canary/status in the background, so a stuck model_mgr cannot
# hang this script: st_try <seconds> -> 0 if it answered in time
st_try() {
    rm -f $HD/st.txt
    (cat /dev/canary/status > $HD/st.txt 2>/dev/null) &
    p=$!
    n=0
    while [ $n -lt $(($1 * 4)) ]; do
        [ -s $HD/st.txt ] && return 0
        sleep 0.25; n=$((n + 1))
    done
    kill -9 $p 2>/dev/null
    return 1
}
st() { st_try 3 && cat $HD/st.txt; }
has() { st | grep -q -- "$1"; }
wait_for() { n=0; while [ $n -lt $(($1 * 2)) ]; do has "$2" && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
deploy() { (echo $1 > /dev/canary/deploy) 2>/dev/null & echo "deploy $1"; }
start() {
    sh $DIR/scripts/canary_stop.sh >/dev/null
    AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
    sleep 3
}
cleanup() {
    slay -f -9 ctrl_ai >/dev/null 2>&1   # the hostile copies too (same name)
    rm -f $M/v5.cnry $M/evil.cnry $M/evil2.cnry /tmp/r8.cnry
}

mkdir -p $HD
cp $BIN/hostile_ai $HD/ctrl_ai   # the hang killer only kills a ".../ctrl_ai"
parts=${*:-R2 R1a R1b R8}

for part in $parts; do
case $part in
R2)
    echo "=== R2: promotion while the active model is on probation"
    start
    cp $M/v2.cnry $M/v5.cnry
    deploy $M/v4.cnry
    wait_for 20 "active=v4 (PROBATION) standby=v2"; check $? "R2: v4 promoted, v2 standby"
    sleep 2
    deploy $M/v5.cnry
    wait_for 10 "shadow: v5 SHADOW_EVAL"; check $? "R2: v5 in shadow while v4 is on probation"
    # v5's window ends ~10 s later, v4's probation ~8 s after that
    wait_for 30 "active=v5"; check $? "R2: v5 promoted in the end"
    st | grep -E "PROMOTE|STABLE" | tail -n 4
    # the order of the events: v4 STABLE must come before v5's PROMOTE
    st | awk '/STABLE +v4/ {s = $4} /PROMOTE +v5/ {p = $4} END {exit !(s != "" && p != "" && s + 0 < p + 0)}'
    check $? "R2: v5 promoted only after v4 became STABLE"
    has "active=v5 (PROBATION) standby=v4"; check $? "R2: v4 (proven) is v5's standby"
    sh $DIR/scripts/canary_stop.sh >/dev/null
    cleanup
    ;;
R1a)
    echo "=== R1a: an AI server that holds the eval thread"
    start
    cp $M/v2.cnry $M/evil.cnry
    $HD/ctrl_ai -n evil -r 5 -t 60 > $HD/evil.log 2>&1 &
    sleep 1
    deploy $M/evil.cnry
    # the eval thread is held inside the step that would publish "shadow: evil",
    # so the shadow shows up only once the thread is released
    wait_for 10 "shadow: evil REJECTED"; check $? "R1a: evil rejected within 10 s (instance killed, eval released)"
    slog2info 2>/dev/null | grep -E "holds the eval thread|kill request by version|SIGKILL" | tail -n 3
    # "evi[l]": the pattern must not match this grep's own arguments
    pidin -F "%A" 2>/dev/null | grep -q -- "-n evi[l] -r"; [ $? -ne 0 ]; check $? "R1a: the hostile instance is gone (it runs for 60 s unless killed)"
    deploy $M/v3.cnry
    wait_for 20 "shadow: v3 REJECTED"; check $? "R1a: the next deploy (v3) is evaluated as usual"
    has "mode=AI active=v2"; check $? "R1a: v2 kept command"
    st | grep -q "flags=.*CRASHED"; [ $? -ne 0 ]; check $? "R1a: the plant never CRASHED"
    cleanup
    sh $DIR/scripts/canary_stop.sh >/dev/null
    ;;
R1b)
    echo "=== R1b: an AI server that holds model_mgr's warm-up"
    start
    cp $M/v2.cnry $M/evil2.cnry
    $HD/ctrl_ai -n evil2 -r 0 -t 60 > $HD/evil2.log 2>&1 &
    sleep 1
    deploy $M/evil2.cnry
    sleep 4
    st_try 3; check $? "R1b: /dev/canary/status answers 4 s after the deploy"
    has "mode=AI active=v2"; check $? "R1b: v2 kept command"
    cleanup
    sh $DIR/scripts/canary_stop.sh >/dev/null
    ;;
R8)
    echo "=== R8: models only from $M"
    start
    cp $M/v2.cnry /tmp/r8.cnry
    (echo /tmp/r8.cnry > /dev/canary/deploy) 2>/dev/null; r=$?
    [ $r -ne 0 ]; check $? "R8: /tmp/r8.cnry refused"
    has "shadow: r8"; [ $? -ne 0 ]; check $? "R8: no shadow r8"
    cleanup
    sh $DIR/scripts/canary_stop.sh >/dev/null
    ;;
esac
done
[ $fail -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $fail
