#!/bin/sh
# test_v1_stress.sh - V1 experiment: does twin work cause the active model to
# miss its deadline?  v2 is active and STABLE in all three phases:
#   A  rest:   no twin work
#   B  self:   twin rollouts in a loop on v2 itself (same instance and connection)
#   C  other:  twin rollouts in a loop on v4 (another instance, same prio 20)
# Each phase runs SECS seconds (default 120). For each one it prints the AI
# RTT histogram, V1 blamed with the supervisor on time, platform faults, every
# "V1 blamed" log line (errno, RTT, lateness, eval twin busy) and ctrl_ai's
# worst heartbeat and request times.
#
# Run as root on the target: sh /data/canary/scripts/test_v1_stress.sh [SECS]
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
SECS=${1:-120}

phase() {
    name=$1; ai=$2; sup=$3
    sh $DIR/scripts/canary_stop.sh >/dev/null
    AI="$ai" SUP_ARGS="$sup" sh $DIR/scripts/canary_start.sh >/dev/null
    t0=$(date +%s)
    sleep $SECS
    echo "=== phase $name ($SUP_ARGS $sup, ${SECS}s)"
    $BIN/canary_stat -e 0 | grep -E "^supervisor: tick|misses|v1_blamed|platform_faults|STRESS"
    echo "--- V1 blamed (supervisor on time)"
    slog2info -b canary_supervisor 2>/dev/null | grep "V1 blamed" | tail -n 20
    echo "--- ctrl_ai service times (per 10 s)"
    slog2info -b canary_ctrl_ai 2>/dev/null | grep "last 10 s" | tail -n 12
}

phase A "v2" "-a v2"
phase B "v2" "-a v2 -X v2"
phase C "v2 v4" "-a v2 -X v4"
sh $DIR/scripts/canary_stop.sh >/dev/null
