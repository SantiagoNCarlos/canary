#!/usr/bin/env bash
# make bbfetch: copy the black box dumps (qnx:/data/canary/bb/*.bin) to $1.
#
# Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
set -uo pipefail
. "$(dirname "$0")/qnx_env.sh"
out=${1:-build/bb}
require_target
mkdir -p "$out"
qscp 60 "$CANARY_TARGET:$CANARY_DIR/bb/*.bin" "$out/" && ls -l "$out"
