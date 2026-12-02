#!/bin/sh
# test_tmo_starved.sh - QNX-3 side finding: when does a TimerTimeout()
# deadline on MsgSend() NOT hold?
#
# canary_tmoprobe (FIFO 55, any CPU) sends to fake_ai (FIFO 20, pinned to
# CPU 0) with a 3 ms deadline, in four situations:
#   A  fixed priority, idle CPU 0                      -> replies in us
#   B  fixed priority, FIFO 40 load on CPU 0 for 2 s   -> the server is woken
#      by the message (READY) but never runs: the send blocks until the load
#      ends, far past its deadline
#   C  inherited priority (-I), same load              -> the server runs at
#      the client's 55, preempts the load and replies in us
#   D  fixed priority, the server hung (it already received and ran), then
#      the same load                                   -> the deadline holds
# Every load is killed by a FIFO 45 watchdog, so the shell gets the CPU back.
# Usage (root, on the target): sh /data/canary/scripts/test_tmo_starved.sh
#
# Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
B=$DIR/bin
P=/tmp/tmo_load.pid
load_on_cpu0() { # $1 = seconds
    rm -f $P
    nohup on -p 45f sh -c "sleep $1; kill -9 \$(cat $P)" </dev/null >/dev/null 2>&1 &
    nohup on -C 0 -p 40f sh -c "echo \$\$ > $P; while :; do :; done" </dev/null >/dev/null 2>&1 &
    sleep 0.3
}
start_ai() {
    slay -f fake_ai >/dev/null 2>&1
    nohup on -C 0 $B/fake_ai -n test "$@" </dev/null >/dev/null 2>&1 &
    sleep 0.3
    AI=$(pidin -p fake_ai -F '%a' | tail -n +2 | head -1)
}
sh $DIR/scripts/canary_stop.sh >/dev/null

start_ai
echo "== A: fixed priority, idle"; $B/canary_tmoprobe -n test -c 2 -g 50
load_on_cpu0 2
echo "== B: fixed priority, FIFO 40 load on the server's CPU for 2 s"; $B/canary_tmoprobe -n test -c 1 -g 0
sleep 2
start_ai -I
load_on_cpu0 2
echo "== C: inherited priority, the same load"; $B/canary_tmoprobe -n test -c 2 -g 50
sleep 2
start_ai
kill -USR1 $AI
echo "== D: fixed priority, the server hangs inside the request, then the same load"
$B/canary_tmoprobe -n test -c 1 -g 0
load_on_cpu0 1
$B/canary_tmoprobe -n test -c 2 -g 50
sleep 1
kill -USR2 $AI 2>/dev/null
slay -f fake_ai >/dev/null 2>&1
exit 0
