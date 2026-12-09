# Shared settings for the non-interactive target scripts (sourced, not run).
# Every ssh/scp call uses BatchMode (never prompts), no -t, and is wrapped in
# a local `timeout` so nothing can hang the caller.
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0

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

# Batch policy (CONTRIBUTING.md, rule 11):
#   - run 1 of a batch is its smoke run: if it fails, the batch stops there,
#     on any target;
#   - after it, the batch stops at the MAX_FAIL-th failure: 1 on KVM (the
#     first failure is analysed before going on), 2 on TCG (one isolated
#     failure is the known jitter); MAX_FAIL=0 never stops.
# batch_stop <run> <failures so far> -> 0 (and the reason on stderr) when the
# batch must stop now.
batch_max_fail() {
    if [ -n "${MAX_FAIL:-}" ]; then echo "$MAX_FAIL"
    elif [ "${TARGET:-kvm}" = tcg ] || [ "$CANARY_TARGET" = qnx ]; then echo 2
    else echo 1; fi
}
batch_stop() {
    local run="$1" nfail="$2" max
    max=$(batch_max_fail)
    [ "$nfail" -gt 0 ] || return 1
    if [ "$run" -eq 1 ]; then
        echo "BATCH STOPPED: the smoke run (run 1) failed: investigate before running the batch" >&2
        return 0
    fi
    if [ "$max" -gt 0 ] && [ "$nfail" -ge "$max" ]; then
        echo "BATCH STOPPED (fail-fast): $nfail failed run(s), limit $max on $CANARY_TARGET (MAX_FAIL=0 to disable)" >&2
        return 0
    fi
    return 1
}

# require_deployed: the target runs exactly the local build, or exit 1
require_deployed() {
    CANARY_TARGET="$CANARY_TARGET" make -s --no-print-directory -C "$(dirname "${BASH_SOURCE[0]}")/.." verify-deploy || {
        echo "the target does not run the local build: make deploy first (batch not started)" >&2
        exit 1
    }
}
