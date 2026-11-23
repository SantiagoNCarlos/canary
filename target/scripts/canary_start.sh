#!/bin/sh
# canary_start.sh - start the Canary system on the target, in dependency order.
# Each process sets its own SCHED_FIFO priority from common/params.json, so
# they are launched plainly; stdio goes to $DIR/log/<name>.log and every
# process is detached so the caller (ssh) returns immediately.
#
# Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
LOG=$DIR/log
mkdir -p $LOG
# Optional extra arguments, e.g. PLANT_ARGS="-t 0.3" SUP_ARGS="-a v2"
PLANT_ARGS=${PLANT_ARGS:-}
SUP_ARGS=${SUP_ARGS:-}

launch() {
    name=$1; shift
    if [ ! -x $BIN/$name ]; then
        echo "skip $name (not built yet)"
        return 0
    fi
    if pidin -p $name >/dev/null 2>&1 && pidin -p $name | grep -q $name; then
        echo "$name already running"
        return 0
    fi
    nohup $BIN/$name "$@" </dev/null >$LOG/$name.log 2>&1 &
    echo "started $name (pid $!)"
}

# wait_name <service> : wait (max 3 s) for /dev/name/local/<service>
wait_name() {
    waitfor /dev/name/local/$1 3 >/dev/null 2>&1 || echo "warning: $1 did not appear"
}

launch plant_sim $PLANT_ARGS;    [ -x $BIN/plant_sim ]    && wait_name canary/plant
launch actuator_drv; [ -x $BIN/actuator_drv ] && wait_name canary/actuator
launch ctrl_safe;    [ -x $BIN/ctrl_safe ]    && wait_name canary/ctrl_safe
launch supervisor $SUP_ARGS;   [ -x $BIN/supervisor ]   && wait_name canary/supervisor
launch telemetry
exit 0
