#!/bin/sh
# canary_stop.sh - stop every Canary process: SIGTERM, wait, then SIGKILL.
# HAM is stopped after the SIGTERM round (a clean exit is not a death HAM acts
# on, and the supervisor detaches itself first) and before any SIGKILL, so it
# does not restart what we kill.
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
PROCS="telemetry canary_direct supervisor ctrl_ai model_mgr ctrl_safe actuator_drv blackbox plant_sim"
for p in $PROCS; do slay -f -15 $p >/dev/null 2>&1; done
sleep 1
DIR=${CANARY_DIR:-/data/canary}
if pidin -p ham 2>/dev/null | grep -q ham; then
    # hamctrl -stop is the documented way (it also stops the Guardian).
    LD_LIBRARY_PATH=$DIR/lib $DIR/bin/hamctrl -stop >/dev/null 2>&1 || slay -f -9 ham >/dev/null 2>&1
    sleep 1
fi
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
