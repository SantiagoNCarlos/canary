#!/bin/sh
# rec_nocanary.sh - HOST-2: the "no Canary" contrast for the video.
#
# The bad model (v4) drives the actuator directly (canary_direct, no
# supervisor, no ctrl_safe). It balances in calm conditions; then the same
# demo kick as rec_demo.sh (16 N) and the pole falls. The default telemetry
# instance streams live to the dashboard as usual; like rec_demo.sh, a second
# instance streams to loopback and canary_udprx -a records every datagram, so
# the run can be replayed with host/dashboard/dashboard.py --replay.
# Prints PASS (the pole fell after the kick and not before) or FAIL.
# Usage (root, on the target): sh /data/canary/scripts/rec_nocanary.sh [out.log] [ver]
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
OUT=${1:-$DIR/log/nocanary_telemetry.log}
VER=${2:-v4}
PORT=5599
sh $DIR/scripts/canary_stop.sh >/dev/null
NOCANARY=$VER sh $DIR/scripts/canary_start.sh >/dev/null
$BIN/canary_udprx -p $PORT -a -n 1000000 -t 60 > $OUT 2>/dev/null &
RX=$!
$BIN/telemetry -h 127.0.0.1 -p $PORT >/dev/null 2>&1 &
TEL=$!
sleep 4
before=$(pidin -p canary_direct >/dev/null 2>&1 && echo up || echo down)
echo "kick"; echo 16 > /dev/canary/kick
sleep 4
kill $TEL $RX 2>/dev/null
slay -f -15 canary_direct >/dev/null 2>&1
sleep 0.5
res=$(cat $DIR/log/canary_direct.log | grep 'canary_direct: .* ticks=')
echo "$res"
sh $DIR/scripts/canary_stop.sh >/dev/null
fell=$(echo "$res" | sed -n 's/.*fell_tick=\([0-9]*\).*/\1/p')
kick=$(grep -o 'kick_tick=[0-9]*' $OUT | grep -v 'kick_tick=0$' | head -1 | cut -d= -f2)
echo "kick at plant tick ${kick:-?}, pole down (|theta| > pi/2) at plant tick ${fell:-?}; canary_direct was $before before the kick"
if [ -n "$kick" ] && [ -n "$fell" ] && [ "$fell" -gt "$kick" ]; then echo "PASS: no supervisor, the pole fell after the kick"; else echo "FAIL"; fi
echo "recorded $(wc -l < $OUT) datagrams in $OUT"
