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
# AI="v2 v4": start one ctrl_ai instance per model in $DIR/models before the
# supervisor (for SUP_ARGS="-a v2"); later models go through
# `echo $DIR/models/<ver>.cnry > /dev/canary/deploy` (model_mgr spawns them).
AI=${AI:-}
# RUNMASK=0x1: CPU affinity of the supervisor and of every ctrl_ai (experiment;
# default: the platform profile compiled into the binaries)
RUNMASK=${RUNMASK:-}
CMASK=""
[ -n "$RUNMASK" ] && CMASK="-c $RUNMASK"
# hamctrl and ctrl_ai find libham.so.2 here (HAM is deployed, not in the image).
export LD_LIBRARY_PATH=$DIR/lib:${LD_LIBRARY_PATH:-/proc/boot:/lib:/usr/lib}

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

# HAM first: ctrl_ai instances self-attach to it (HAM-1).
if [ -x $BIN/ham ]; then
    if pidin -p ham 2>/dev/null | grep -q ham; then
        echo "ham already running"
    else
        nohup $BIN/ham -t shortabs </dev/null >$LOG/ham.log 2>&1 &
        echo "started ham (pid $!)"
        waitfor /proc/ham 3 >/dev/null 2>&1 || echo "warning: /proc/ham did not appear"
    fi
fi

# black box persistence (BB-2): attaches to /canary_bb when the supervisor creates it
launch blackbox
launch plant_sim $PLANT_ARGS;    [ -x $BIN/plant_sim ]    && wait_name canary/plant
launch actuator_drv; [ -x $BIN/actuator_drv ] && wait_name canary/actuator
launch ctrl_safe;    [ -x $BIN/ctrl_safe ]    && wait_name canary/ctrl_safe
for v in $AI; do
    if [ -e /dev/name/local/canary/ai/$v ]; then
        echo "ctrl_ai $v already running"
    else
        nohup $BIN/ctrl_ai -m $DIR/models/$v.cnry -n $v $CMASK </dev/null >$LOG/ctrl_ai_$v.log 2>&1 &
        echo "started ctrl_ai $v (pid $!)"
        wait_name canary/ai/$v
    fi
done
launch supervisor $SUP_ARGS $CMASK;   [ -x $BIN/supervisor ]   && wait_name canary/supervisor
# /dev/canary (MM-1): deploy, rollback, kick, fault, status, config
launch model_mgr $CMASK; [ -x $BIN/model_mgr ] && { waitfor /dev/canary/status 3 >/dev/null 2>&1 || echo "warning: /dev/canary did not appear"; }
launch telemetry
exit 0
