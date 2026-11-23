#!/bin/sh
# canary_demo.sh - placeholder for TST-2. For now a smoke test: start the
# system, let it run for T seconds, verify the started processes are still
# alive and the plant never crashed, stop, and print PASS or FAIL last.
#
# Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
T=${1:-10}
sh $DIR/scripts/canary_stop.sh >/dev/null
sh $DIR/scripts/canary_start.sh
sleep $T
fail=0
for p in plant_sim actuator_drv ctrl_safe supervisor telemetry; do
    [ -x $DIR/bin/$p ] || continue
    if pidin -p $p 2>/dev/null | grep -q $p; then echo "alive: $p"; else echo "DEAD: $p"; fail=1; fi
done
if [ -x $DIR/bin/plant_sim ] && grep -q CRASHED $DIR/log/plant_sim.log 2>/dev/null; then
    echo "plant CRASHED"; fail=1
fi
sh $DIR/scripts/canary_stop.sh >/dev/null
[ $fail -eq 0 ] && echo PASS || echo FAIL
