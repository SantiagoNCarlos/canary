#!/bin/sh
# test_qnx3_inherit.sh - QNX-3: the priority-inheritance trap, measured.
#
# By default a QNX server thread runs at the priority of the client whose
# message it received. If an AI that inherited the supervisor's 55 hangs while
# serving it, it keeps spinning at 55. ctrl_ai's channel is created with
# _NTO_CHF_FIXED_PRIORITY, so a hung AI stays at its own 20. This script shows
# the difference with fake_ai (same channel flags as ctrl_ai; -I removes
# _NTO_CHF_FIXED_PRIORITY):
#   - CPU 0 holds the AI and ctrl_safe (50); with "load", also a CPU-bound
#     process at FIFO 40, an intermediate priority (above the AI's 20, below
#     ctrl_safe's 50). The supervisor (55) and the plant (60) run on any CPU.
#   - The load starts, then the AI hangs inside a request for HANG_S seconds,
#     then the AI is released and the load stopped.
#   - Measured over that window: plant ticks without a fresh command
#     (stale_ticks: the control loop was lost), the supervisor's longest
#     period, ctrl_safe and AI deadline misses, and the priority of the hung
#     AI thread as pidin shows it. The miss counters only move when the
#     supervisor gets control back, so they are read after the release.
# Usage (root, on the target):
#   sh /data/canary/scripts/test_qnx3_inherit.sh fixed|inherit [load|noload] [hang_s]
# on -C/-p: https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/o/on.html
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
B=$DIR/bin
MODE=${1:-fixed}
LOAD=${2:-load}
HANG_S=${3:-3}
FLAG=""
[ "$MODE" = inherit ] && FLAG=-I
misses() { $B/canary_stat | sed -n 's/.*misses safe=\([0-9]*\) ai=\([0-9]*\) act=\([0-9]*\).*/\1 \2 \3/p' | head -1; }
stale() { $B/canary_stat | sed -n 's/^plant:.*stale_ticks=\([0-9]*\).*/\1/p' | head -1; }

sh $DIR/scripts/canary_stop.sh >/dev/null
slay -f fake_ai >/dev/null 2>&1
nohup on -C 0 $B/fake_ai -n test $FLAG </dev/null >$DIR/log/fake_ai.log 2>&1 &
sleep 0.3
AI=$(pidin -p fake_ai -F '%a' | tail -n +2 | head -1)
ON_ctrl_safe="on -C 0" SUP_ARGS="-a test" sh $DIR/scripts/canary_start.sh >/dev/null
sleep 3
set -- $(misses); s0=$1; a0=$2
st0=$(stale)
rm -f /tmp/qnx3_load.pid
if [ "$LOAD" = load ]; then
    # safety net at FIFO 45 (above the load): it dies even if the shell never gets CPU 0 back
    nohup on -p 45f sh -c "sleep $((HANG_S + 3)); kill -9 \$(cat /tmp/qnx3_load.pid) 2>/dev/null" </dev/null >/dev/null 2>&1 &
    nohup on -C 0 -p 40f sh -c 'echo $$ > /tmp/qnx3_load.pid; while :; do :; done' </dev/null >/dev/null 2>&1 &
fi
sleep 1
echo "mode=$MODE $LOAD (fake_ai $FLAG): AI and ctrl_safe on CPU 0$( [ "$LOAD" = load ] && echo ', plus a FIFO 40 load')"
echo "threads 1 s into the window (pid tid name prio state blocked-on):"
pidin -F '%a %b %N %p %J %B' | grep -E 'supervisor|ctrl_safe|fake_ai| sh ' | grep -v -E 'ksh|SIGSUSPEND'
kill -USR1 $AI
sleep 1
echo "hung AI thread (pid tid name prio state):"
pidin -p fake_ai -F '%a %b %N %p %J' | tail -n +2
sleep $((HANG_S - 1))
kill -USR2 $AI
[ -f /tmp/qnx3_load.pid ] && kill $(cat /tmp/qnx3_load.pid) 2>/dev/null
sleep 1
set -- $(misses); s1=$1; a1=$2
st1=$(stale)
pmax=$($B/canary_stat | sed -n 's/.*period_us mean=[0-9.]* min=[0-9.]* max=\([0-9.]*\).*/\1/p' | head -1)
echo "RESULT mode=$MODE $LOAD hang=${HANG_S}s window=$((HANG_S + 2))s: plant ticks without a command: $((st1 - st0)); supervisor max period: ${pmax} us; ctrl_safe misses: $((s1 - s0)); AI timeouts: $((a1 - a0))"
slay -f fake_ai >/dev/null 2>&1
sh $DIR/scripts/canary_stop.sh >/dev/null
