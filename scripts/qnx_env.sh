# Shared settings for the non-interactive target scripts (sourced, not run).
# Every ssh/scp call uses BatchMode (never prompts), no -t, and is wrapped in
# a local `timeout` so nothing can hang the caller.
#
# Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0

# TARGET=kvm (default) -> ssh alias qnx-kvm; TARGET=tcg -> qnx (QEMU TCG on the Mac).
# The Makefile exports both; scripts run directly get the same default.
case "${TARGET:-kvm}" in
    tcg) CANARY_TARGET="${CANARY_TARGET:-qnx}" ;;
    *)   CANARY_TARGET="${CANARY_TARGET:-qnx-kvm}" ;;
esac
CANARY_DIR="${CANARY_DIR:-/data/canary}"
SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=2)

# qssh <timeout-seconds> <remote command...>
qssh() {
    local t="$1"; shift
    timeout --kill-after=5 "$t" ssh "${SSH_OPTS[@]}" "$CANARY_TARGET" "$@"
}

# qscp <timeout-seconds> <scp args...>
qscp() {
    local t="$1"; shift
    timeout --kill-after=5 "$t" scp -q "${SSH_OPTS[@]}" "$@"
}

require_target() {
    if ! timeout 10 ssh -q "${SSH_OPTS[@]}" "$CANARY_TARGET" true; then
        if [ "$CANARY_TARGET" = qnx-kvm ]; then
            echo "QEMU/KVM no responde: arrancar ~/qnx-qemu/boot-kvm.sh en la sesion tmux qemu-kvm de kvmhost (QEMU/KVM is not answering: start it in tmux session qemu-kvm on kvmhost)" >&2
        else
            echo "QEMU no responde: correr ~/qnx-qemu/boot-x86.sh en el Mac (QEMU is not answering: run ~/qnx-qemu/boot-x86.sh on the Mac)" >&2
        fi
        exit 1
    fi
}

# Process names managed by canary_start.sh / canary_stop.sh.
CANARY_PROCS="plant_sim actuator_drv ctrl_safe supervisor canary_direct telemetry model_mgr blackbox ctrl_ai ham"
