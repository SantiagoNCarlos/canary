#!/usr/bin/env bash
# make deploy: copy binaries, target scripts and models to $CANARY_DIR on the target.
# Usage: deploy.sh <binary>...
set -euo pipefail
. "$(dirname "$0")/qnx_env.sh"
cd "$(dirname "$0")/.."
require_target
qssh 20 "mkdir -p $CANARY_DIR/bin $CANARY_DIR/scripts $CANARY_DIR/models $CANARY_DIR/bb $CANARY_DIR/log"
if [ "$#" -gt 0 ]; then
    qscp 120 "$@" "$CANARY_TARGET:$CANARY_DIR/bin/"
fi
qscp 60 target/scripts/*.sh "$CANARY_TARGET:$CANARY_DIR/scripts/"
shopt -s nullglob
models=(build/models/*.cnry)
if [ "${#models[@]}" -gt 0 ]; then
    qscp 60 "${models[@]}" "$CANARY_TARGET:$CANARY_DIR/models/"
fi
qssh 20 "chmod 755 $CANARY_DIR/bin/* $CANARY_DIR/scripts/*.sh"
echo "deployed $# binaries to $CANARY_TARGET:$CANARY_DIR"
qssh 20 "ls -l $CANARY_DIR/bin"
