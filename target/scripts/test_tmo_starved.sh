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
#   E  the whole of Canary (v2 active, nothing pinned) under one FIFO 40 load
#      per CPU for LOAD_S seconds: the supervisor must keep every tick (its
#      AI calls go through caller threads, ai_call.c) and the plant must not
#      lose its command or crash; prints PASS or FAIL
# Every load is killed by a FIFO 45 watchdog, so the shell gets the CPU back.
# Usage (root, on the target): sh /data/canary/scripts/test_tmo_starved.sh [LOAD_S]
#   (only E: ONLY_CANARY=1 sh .../test_tmo_starved.sh)
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
B=$DIR/bin
P=/tmp/tmo_load.pid
LOAD_S=${1:-3}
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
[ -n "$ONLY_CANARY" ] && SKIP=1

if [ -z "$SKIP" ]; then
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
fi

# E: the whole of Canary under one FIFO 40 load per CPU
stat_val() { $B/canary_stat | sed -n "$1" | head -1; }
NCPU=$(pidin info | grep -c "^Processor")
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
sleep 3
st0=$(stat_val 's/^plant:.*stale_ticks=\([0-9]*\).*/\1/p')
t0=$(stat_val 's/^plant: tick=\([0-9]*\).*/\1/p')
rm -f /tmp/tmo_loads
nohup on -p 45f sh -c "sleep $LOAD_S; kill -9 \$(cat /tmp/tmo_loads)" </dev/null >/dev/null 2>&1 &
i=0
while [ $i -lt $NCPU ]; do
    nohup on -C $i -p 40f sh -c 'echo $$ >> /tmp/tmo_loads; while :; do :; done' </dev/null >/dev/null 2>&1 &
    i=$((i + 1))
done
sleep $((LOAD_S + 2))
st1=$(stat_val 's/^plant:.*stale_ticks=\([0-9]*\).*/\1/p')
t1=$(stat_val 's/^plant: tick=\([0-9]*\).*/\1/p')
flags=$(stat_val 's/^plant:.*flags=\([A-Z|]*\).*/\1/p')
pmax=$(stat_val 's/.*period_us mean=[0-9.]* min=[0-9.]* max=\([0-9.]*\).*/\1/p')
over=$(stat_val 's/.*overruns=\([0-9]*\).*/\1/p')
busy=$(stat_val 's/.*ai_caller_busy=\([0-9]*\).*/\1/p')
echo "== E: Canary (v2 active) under $NCPU FIFO 40 load(s), one per CPU, for ${LOAD_S}s"
$B/canary_stat | grep -E 'period_us|rtt_max_us|ai_caller_busy'
stale=$((st1 - st0))
echo "plant ticks in the window: $((t1 - t0)); without a command: $stale; plant flags: $flags; supervisor max period ${pmax} us, overruns $over; ticks with the AI caller busy: $busy"
if [ "$stale" -eq 0 ] && [ "$flags" = OK ] && [ "${over:-1}" -eq 0 ]; then echo "PASS: every tick kept, the plant never lost its command"; else echo "FAIL"; fi
sh $DIR/scripts/canary_stop.sh >/dev/null
exit 0
