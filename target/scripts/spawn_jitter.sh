#!/bin/sh
# spawn_jitter.sh - does secpolgenerate's learning (secpol "open" mode) delay
# the supervisor's tick when Canary starts and spawns models?
#
# N cycles of: start Canary (v2 active), deploy v3 3 s later (model_mgr spawns
# a canary_ai_t instance), read the supervisor's platform faults and wake-up
# lateness, stop. Mode:
#   plain  - nothing else runs: secpolgenerate observes the kernel trace and
#            learns, as in normal operation;
#   traced - tracelogger holds the kernel trace for the whole cycle, so
#            secpolgenerate sees no events (it logs nothing for the cycle: every
#            ctrl_ai start normally logs a refused setuid:0; checked per cycle).
# Same workload in both modes: if the late ticks appear only in "plain", they
# come from secpolgenerate's learning machinery.
#
# Usage (root, on the target): sh /data/canary/scripts/spawn_jitter.sh <plain|traced> [cycles]
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
MODE=${1:-plain}
N=${2:-8}
KEV=/dev/shmem/spawn_jitter.kev
tot_pf=0; tot_ge2=0; worst=0; seen=0
lastlog() { slog2info -b secpolgenerate 2>/dev/null | tail -n 1; }
i=1
while [ $i -le $N ]; do
    sh $DIR/scripts/canary_stop.sh >/dev/null
    if [ "$MODE" = traced ]; then
        rm -f $KEV
        tracelogger -w -s 9 -k 64 -b 2048 -f $KEV >/dev/null 2>&1 &
        TL=$!
        sleep 0.5
    fi
    l0=$(lastlog)
    AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
    sleep 3
    echo $DIR/models/v3.cnry > /dev/canary/deploy
    sleep 3
    line=$(grep "wake_late" /dev/canary/status)
    # every ctrl_ai start makes secpolgenerate log a refused setuid:0 (ISO-3),
    # but only if it sees the kernel trace
    if [ "$(lastlog)" != "$l0" ]; then saw=yes; seen=$((seen + 1)); else saw=no; fi
    pf=$(echo "$line" | sed -n 's/.*platform_faults=\([0-9]*\).*/\1/p')
    wmax=$(echo "$line" | sed -n 's/.*wake_late max=\([0-9]*\).*/\1/p')
    ge2=$(echo "$line" | sed -n 's/.*<5 \([0-9]*\) >=5 \([0-9]*\).*/\1 \2/p' | awk '{print $1 + $2}')
    echo "$MODE cycle $i: platform_faults=$pf wake_late_max=${wmax}us ticks>=2ms=$ge2 secpolgenerate_saw_the_spawns=$saw"
    tot_pf=$((tot_pf + pf)); tot_ge2=$((tot_ge2 + ge2)); [ "$wmax" -gt "$worst" ] && worst=$wmax
    sh $DIR/scripts/canary_stop.sh >/dev/null
    if [ "$MODE" = traced ]; then wait $TL; rm -f $KEV; fi
    sleep 1
    i=$((i + 1))
done
echo "TOTAL $MODE $N cycles: platform_faults=$tot_pf ticks>=2ms=$tot_ge2 worst_wake_late=${worst}us cycles_seen_by_secpolgenerate=$seen"
