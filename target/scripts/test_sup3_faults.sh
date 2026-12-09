#!/bin/sh
# test_sup3_faults.sh - SUP-3 / SUP-4 checks on the target with fake_ai.
#   1. nan   -> rejected by V2, SAFE in the same tick; after clearing, control
#               returns to the AI only after T_recover (1 s)
#   2. spike -> rejected by V3/V2
#   3. a destabilizing AI (fake_ai -g -1, positive feedback) as the active
#      controller -> rejected by V4 repeatedly, the plant never crashes
# Prints canary_stat snapshots; the caller checks them.
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
B=$DIR/bin
run_ai() {
    sh $DIR/scripts/canary_stop.sh >/dev/null
    nohup $B/fake_ai -n test "$@" </dev/null >$DIR/log/fake_ai.log 2>&1 &
    AI=$!
    sleep 0.3
    SUP_ARGS="-a test" sh $DIR/scripts/canary_start.sh >/dev/null
    sleep 2.5
}
snap() { echo "=== $1"; $B/canary_stat | grep -E 'plant:|mode=|V\(x\)'; }

run_ai
snap "1. good AI"
kill -HUP $AI; sleep 0.3
snap "1. nan injected"
kill -USR2 $AI; sleep 0.6
snap "1. nan cleared +0.6 s (must still be SAFE)"
sleep 1.0
snap "1. nan cleared +1.6 s (must be AI again)"
kill -ALRM $AI; sleep 0.3
snap "2. spike injected"
kill -USR2 $AI; sleep 1.6
snap "2. spike cleared +1.6 s"
slay -f fake_ai >/dev/null 2>&1

run_ai -g -1
i=0; while [ $i -lt 6 ]; do $B/canary_kick 2 100 >/dev/null; sleep 1; i=$((i+1)); done
snap "3. destabilizing AI active for ~8 s with kicks"
echo "=== slog2"; slog2info -b canary_supervisor 2>/dev/null | grep -E 'rejected|-> AI' | tail -n 6
slay -f fake_ai >/dev/null 2>&1
sh $DIR/scripts/canary_stop.sh >/dev/null
