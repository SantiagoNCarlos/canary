#!/bin/sh
# canary_stop.sh - stop every Canary process: SIGTERM, wait, then SIGKILL.
#
# Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
PROCS="telemetry supervisor ctrl_ai model_mgr ctrl_safe actuator_drv blackbox plant_sim"
for p in $PROCS; do slay -f -15 $p >/dev/null 2>&1; done
sleep 1
left=0
for p in $PROCS; do
    if pidin -p $p 2>/dev/null | grep -q $p; then
        slay -f -9 $p >/dev/null 2>&1
        left=1
    fi
done
[ $left -eq 1 ] && echo "some processes needed SIGKILL"
echo "canary stopped"
exit 0
