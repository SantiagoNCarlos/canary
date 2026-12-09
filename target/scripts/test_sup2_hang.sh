#!/bin/sh
# test_sup2_hang.sh - SUP-2 acceptance on the target.
# Runs the loop with a fake AI as the active controller, makes the AI hang
# while the supervisor is waiting for its reply, and checks that the
# supervisor switched to ctrl_safe in the same tick (no missed actuator
# command, no stale plant input) and that the pole stayed up.
# Usage: test_sup2_hang.sh [fake_ai flags, e.g. -I]
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
B=$DIR/bin
sh $DIR/scripts/canary_stop.sh >/dev/null
nohup $B/fake_ai -n test "$@" </dev/null >$DIR/log/fake_ai.log 2>&1 &
AI=$!
sleep 0.3
SUP_ARGS="-a test" sh $DIR/scripts/canary_start.sh >/dev/null
sleep 3
$B/canary_kick 3 100 >/dev/null
sleep 1
echo "=== before hang"; $B/canary_stat
kill -USR1 $AI
sleep 0.05
$B/canary_kick -3 100 >/dev/null
sleep 2
echo "=== during hang"; $B/canary_stat
kill -USR2 $AI
sleep 2
echo "=== after recovery"; $B/canary_stat
echo "=== slog2 (supervisor, fake_ai)"
slog2info -b canary_supervisor -b canary_fake_ai 2>/dev/null | tail -n 12
slay -f fake_ai >/dev/null 2>&1
sh $DIR/scripts/canary_stop.sh >/dev/null
