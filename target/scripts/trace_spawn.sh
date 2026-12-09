#!/bin/sh
# trace_spawn.sh - kernel trace of a model deploy (spawn of a ctrl_ai instance),
# to find what delays the supervisor's tick on the secpol (open mode) image.
#
# Starts a wide-mode kernel trace (tracelogger -w) into /dev/shmem, starts
# Canary with v2 active and, 3 s later, deploys a model
# (echo <model> > /dev/canary/deploy: model_mgr spawns a new ctrl_ai as
# canary_ai_t). Prints the pids involved and the supervisor's wake-up
# lateness before and after, so the late tick can be found in the trace.
#
# Usage (root, on the target): sh /data/canary/scripts/trace_spawn.sh [model] [seconds]
#   model: v3 (default) ; seconds: trace length (default 8)
# Then on the host: scp qnx-kvm:/dev/shmem/canary_spawn.kev . ;
#                   traceprinter -f canary_spawn.kev > t.txt ; host/trace/kev_gap.py t.txt <supervisor pid>
# tracelogger: https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/t/tracelogger.html
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
MODEL=${1:-v3}
SECS=${2:-8}
OUT=/dev/shmem/canary_spawn.kev
sh $DIR/scripts/canary_stop.sh >/dev/null
rm -f $OUT
# the trace covers Canary's start-up (every process, v2's spawn) and a deploy
tracelogger -w -s $SECS -k 64 -b 2048 -f $OUT >/dev/null 2>&1 &
TL=$!
sleep 0.5
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
sleep 3
for n in supervisor ctrl_ai ctrl_safe actuator_drv plant_sim model_mgr secpolgenerate; do
    echo "pid $n: $(pidin -F '%a %N' | awk -v n=$n '$2 == n {printf "%s ", $1}')"
done
grep "wake_late" /dev/canary/status
echo "deploy $MODEL"
echo $DIR/models/$MODEL.cnry > /dev/canary/deploy
wait $TL
ls -l $OUT
grep "wake_late" /dev/canary/status
echo "new ctrl_ai: $(pidin -F '%a %_ %N' | awk '$3 == "ctrl_ai" {printf "%s(%s) ", $1, $2}')"
sh $DIR/scripts/canary_stop.sh >/dev/null
