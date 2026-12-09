#!/bin/sh
# trace_hang.sh - QNX-1: kernel trace of a switch caused by an AI hang.
#
# Starts Canary with v2 active, starts a wide-mode kernel trace
# (tracelogger -w) into /dev/shmem, and one second into it makes v2 hang
# inside its next request (echo "v2 hang" > /dev/canary/fault). The trace
# shows the supervisor's MsgSend to ctrl_ai that is never replied, the
# TimerTimeout that unblocks it with ETIMEDOUT, and the MsgSend to ctrl_safe
# and to the actuator in the same tick; then model_mgr's hang killer and the
# HAM restart. Prints the pids of the processes involved (for
# host/trace/kev_switch.py) and the supervisor's counters and events.
#
# Usage (root, on the target): sh /data/canary/scripts/trace_hang.sh [seconds]
# Then on the host: scp qnx-kvm:/dev/shmem/canary_hang.kev . ;
#                   traceprinter -f canary_hang.kev > t.txt ; host/trace/kev_switch.py t.txt
# tracelogger: https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/t/tracelogger.html
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
SECS=${1:-4}
OUT=/dev/shmem/canary_hang.kev
sh $DIR/scripts/canary_stop.sh >/dev/null
AI=v2 SUP_ARGS="-a v2" sh $DIR/scripts/canary_start.sh >/dev/null
sleep 5
for n in supervisor ctrl_ai ctrl_safe actuator_drv plant_sim model_mgr; do
    echo "pid $n: $(pidin -F '%a %N' | awk -v n=$n '$2 == n {printf "%s ", $1}')"
done
rm -f $OUT
# -k/-b: bigger kernel and logger buffers, so a busy second does not drop events
tracelogger -w -s $SECS -k 64 -b 2048 -f $OUT >/dev/null 2>&1 &
TL=$!
sleep 1
echo "hang v2"
echo "v2 hang" > /dev/canary/fault
wait $TL
ls -l $OUT
grep -E "rtt_max|switch|platform_faults|v1_blamed" /dev/canary/status
sed -n '/^events/,$p' /dev/canary/status | tail -n 12
sh $DIR/scripts/canary_stop.sh >/dev/null
