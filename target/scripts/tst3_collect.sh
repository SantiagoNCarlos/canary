#!/bin/sh
# tst3_collect.sh - TST-3: collect the numbers for the measurements table.
#   1. Canary with v2 active, REST_S seconds at rest
#   2. N hang faults of the active model, GAP_S seconds apart (each one: the
#      supervisor's deadline fires, ctrl_safe takes over in the same tick,
#      model_mgr kills the hung instance, HAM restarts it, v2 is back after
#      the recovery hysteresis)
#   3. canary_stat after each phase, and a copy of the whole black box ring
#      (/dev/shmem/canary_bb, ~11 min of ticks) for host/tst3_stats.py
# Usage (root, on the target): sh /data/canary/scripts/tst3_collect.sh [out_dir] [rest_s] [n] [gap_s]
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
OUT=${1:-$DIR/log/tst3}
REST_S=${2:-300}
N=${3:-10}
GAP_S=${4:-6}
mkdir -p $OUT
sh $DIR/scripts/canary_stop.sh >/dev/null
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
sleep $REST_S
$DIR/bin/canary_stat > $OUT/status_rest.txt
i=1
while [ $i -le $N ]; do
    echo "v2 hang" > /dev/canary/fault
    sleep $GAP_S
    i=$((i + 1))
done
$DIR/bin/canary_stat > $OUT/status_faults.txt
cp /dev/shmem/canary_bb $OUT/ring.bin
sh $DIR/scripts/canary_stop.sh >/dev/null
echo "tst3_collect: done, rest ${REST_S}s, $N hang faults; $(ls -l $OUT/ring.bin)"
