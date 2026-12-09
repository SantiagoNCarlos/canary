#!/bin/sh
# trace_v1.sh - kernel trace of Canary with v2 active, for the V1 diagnosis
# (who holds the CPUs while ctrl_ai waits for one) and QNX-1.
#
# Starts Canary with v2, waits for the black box to start its periodic dumps,
# and records a wide-mode kernel trace (tracelogger -w) into /dev/shmem, so
# the trace itself does not write to the disk it is watching. With "deploy",
# v3 is deployed one second into the trace: shadow, eval rollouts, REJECT,
# its event dump and the MM-3 kill all fall inside a 22 s trace.
# Prints the pid of the active ctrl_ai (for host/trace/kev_waits.py --pid).
#
# Usage (root, on the target): sh /data/canary/scripts/trace_v1.sh [seconds] [deploy]
# Then on the host: scp qnx:/dev/shmem/canary_v1.kev . ; traceprinter -f canary_v1.kev > t.txt
#                   host/trace/kev_waits.py t.txt --pid <pid> --svg t.svg
# tracelogger: https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/t/tracelogger.html
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
SECS=${1:-12}
OUT=/dev/shmem/canary_v1.kev
sh $DIR/scripts/canary_stop.sh >/dev/null
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
sleep 8
echo "active ctrl_ai v2: pid $(pidin -F '%a %N' | awk '$2 == "ctrl_ai" {print $1; exit}')"
rm -f $OUT
# -k/-b: bigger kernel and logger buffers, so a busy second does not drop events
tracelogger -w -s $SECS -k 64 -b 2048 -f $OUT >/dev/null 2>&1 &
TL=$!
if [ "$2" = "deploy" ]; then
    sleep 1
    echo "deploy v3"
    echo $DIR/models/v3.cnry > /dev/canary/deploy
fi
wait $TL
ls -l $OUT
grep -E "rtt_max|platform_faults|v1_blamed|shadow:" /dev/canary/status
sh $DIR/scripts/canary_stop.sh >/dev/null
