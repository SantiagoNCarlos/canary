#!/bin/sh
# canary_start.sh - start the Canary system on the target, in dependency order.
# Each process sets its own SCHED_FIFO priority from common/params.json, so
# they are launched plainly; stdio goes to $DIR/log/<name>.log and every
# process is detached so the caller (ssh) returns immediately.
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
DIR=${CANARY_DIR:-/data/canary}
BIN=$DIR/bin
LOG=$DIR/log
mkdir -p $LOG
# Optional extra arguments, e.g. PLANT_ARGS="-t 0.3" SUP_ARGS="-a v2"
PLANT_ARGS=${PLANT_ARGS:-}
SUP_ARGS=${SUP_ARGS:-}
# AI="v2 v4": ctrl_ai instances to spawn at start-up (model_mgr -s), e.g. for
# SUP_ARGS="-a v2"; later models go through
# `echo $DIR/models/<ver>.cnry > /dev/canary/deploy`.
AI=${AI:-}
# NOCANARY=<ver>: HOST-2 baseline for the video. That model drives the actuator
# directly through canary_direct: no supervisor, no ctrl_safe, no black box.
NOCANARY=${NOCANARY:-}
[ -n "$NOCANARY" ] && AI=$NOCANARY
# RUNMASK=0x1: CPU affinity of the supervisor and of every ctrl_ai (experiment;
# default: the platform profile compiled into the binaries)
RUNMASK=${RUNMASK:-}
# Per-target settings written by `make deploy` (TEL_ARGS: telemetry destination);
# an explicit TEL_ARGS in the environment wins.
if [ -z "${TEL_ARGS:-}" ] && [ -f $DIR/target.env ]; then . $DIR/target.env; fi
TEL_ARGS=${TEL_ARGS:-}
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
    # ON_<name>: optional launcher prefix for one process, e.g.
    # ON_ctrl_safe="on -C 0" pins ctrl_safe to CPU 0 (QNX-3 experiment).
    eval "pre=\${ON_$name:-}"
    nohup $pre $BIN/$name "$@" </dev/null >$LOG/$name.log 2>&1 &
    echo "started $name (pid $!)"
}

# wait_name <service> : wait (max 3 s) for /dev/name/local/<service>
wait_name() {
    waitfor /dev/name/local/$1 3 >/dev/null 2>&1 || echo "warning: $1 did not appear"
}

# HAM first: model_mgr attaches every ctrl_ai to it by pid (HAM-1), and the
# supervisor attaches itself (HAM-3).
if [ -x $BIN/ham ]; then
    if pidin -p ham 2>/dev/null | grep -q ham; then
        echo "ham already running"
    else
        # no supplementary groups: HAM's restarts of a ctrl_ai inherit HAM's group
        # list, and an unprivileged instance must have none (ISO-1)
        nohup $BIN/canary_exec $BIN/ham -t shortabs </dev/null >$LOG/ham.log 2>&1 &
        echo "started ham (pid $!)"
        waitfor /proc/ham 3 >/dev/null 2>&1 || echo "warning: /proc/ham did not appear"
    fi
fi

# black box persistence (BB-2): attaches to /canary_bb when the supervisor creates it
[ -z "$NOCANARY" ] && launch blackbox
launch plant_sim $PLANT_ARGS;    [ -x $BIN/plant_sim ]    && wait_name canary/plant
launch actuator_drv; [ -x $BIN/actuator_drv ] && wait_name canary/actuator
[ -z "$NOCANARY" ] && { launch ctrl_safe; [ -x $BIN/ctrl_safe ] && wait_name canary/ctrl_safe; }
# /dev/canary (MM-1) and the model instances: model_mgr spawns every ctrl_ai
# unprivileged and attaches it to HAM by pid (HAM-1). AI="v2 v4" are spawned at
# start-up (-s), before the supervisor, so SUP_ARGS="-a v2" finds its model.
MM_ARGS=""
for v in $AI; do MM_ARGS="$MM_ARGS -s $v"; done
launch model_mgr $CMASK $MM_ARGS; [ -x $BIN/model_mgr ] && { waitfor /dev/canary/status 3 >/dev/null 2>&1 || echo "warning: /dev/canary did not appear"; }
for v in $AI; do wait_name canary/ai/$v; done
if [ -n "$NOCANARY" ]; then
    launch canary_direct -a $NOCANARY
else
    launch supervisor $SUP_ARGS $CMASK;   [ -x $BIN/supervisor ]   && wait_name canary/supervisor
fi
launch telemetry $TEL_ARGS
exit 0
