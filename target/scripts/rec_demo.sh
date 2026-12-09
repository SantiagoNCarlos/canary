#!/bin/sh
# rec_demo.sh - record the dashboard demo on the target (HOST-1).
#
# Runs the model lifecycle once while a second telemetry instance streams to
# loopback and canary_udprx -a writes every datagram to a file, so the run can
# be played back with host/dashboard/dashboard.py --replay (QEMU's user-mode
# network only reaches the Mac, not the VM the build runs in).
#   v2 active -> deploy v3 (rejected in shadow) -> deploy v4 (promoted)
#   -> demo kick -> v4 rolled back by rule (c) -> v2 again
# At the end /dev/canary/status is saved next to the recording, so the
# dashboard's counters can be checked against it.
# --warmup: first run the same lifecycle once without recording (start,
# deploy v3, deploy v4, stop). Meant for the secpol "open" image, where
# secpolgenerate's observation of process starts and spawns can delay a tick
# by several ms (docs/evidence/2026-12-02_iso3_secpol.md, measured effect there).
# Usage (root, on the target): sh /data/canary/scripts/rec_demo.sh [--warmup] [out.log]
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
WARMUP=0
[ "$1" = "--warmup" ] && { WARMUP=1; shift; }
OUT=${1:-$DIR/log/demo_telemetry.log}
PORT=5599
st() { cat /dev/canary/status; }
wait_for() { n=0; while [ $n -lt $(($1 * 2)) ]; do st | grep -q -- "$2" && return 0; sleep 0.5; n=$((n + 1)); done; echo "timeout waiting for: $2"; return 1; }

sh $DIR/scripts/canary_stop.sh >/dev/null
if [ $WARMUP = 1 ]; then
    echo "warm-up run (not recorded)"
    AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
    sleep 3
    echo $DIR/models/v3.cnry > /dev/canary/deploy
    wait_for 20 "shadow: v3 REJECTED"
    echo $DIR/models/v4.cnry > /dev/canary/deploy
    wait_for 20 "active=v4 (PROBATION)"
    sh $DIR/scripts/canary_stop.sh >/dev/null
    sleep 1
fi
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
$BIN/canary_udprx -p $PORT -a -n 1000000 -t 120 > $OUT 2>/dev/null &
RX=$!
$BIN/telemetry -h 127.0.0.1 -p $PORT >/dev/null 2>&1 &
TEL=$!
sleep 3
echo "deploy v3"; echo $DIR/models/v3.cnry > /dev/canary/deploy
wait_for 20 "shadow: v3 REJECTED"
sleep 2
echo "deploy v4"; echo $DIR/models/v4.cnry > /dev/canary/deploy
wait_for 20 "active=v4 (PROBATION)"
sleep 3
echo "kick"; echo 16 > /dev/canary/kick
wait_for 5 "ROLLBACK  v4"
wait_for 10 "mode=AI active=v2"
sleep 4
st > $OUT.status
kill $TEL $RX 2>/dev/null
sh $DIR/scripts/canary_stop.sh >/dev/null
echo "recorded $(wc -l < $OUT) datagrams in $OUT (status in $OUT.status)"
