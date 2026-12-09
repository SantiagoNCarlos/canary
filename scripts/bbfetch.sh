#!/usr/bin/env bash
# make bbfetch: copy the black box dumps (qnx:/data/canary/bb/*.bin) and the
# anchors from slog2 to $1.
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -uo pipefail
. "$(dirname "$0")/qnx_env.sh"
out=${1:-build/bb}
require_target
mkdir -p "$out"
qscp 60 "$CANARY_TARGET:$CANARY_DIR/bb/*.bin" "$out/" && ls -l "$out"
# external anchors published by the blackbox process (slog2 copy; the UDP copy
# is host/anchor_log.py on the Mac)
qssh 30 "slog2info -b canary_blackbox 2>/dev/null | grep 'anchor seq'" > "$out/anchors_slog2.txt"
echo "$(wc -l < "$out/anchors_slog2.txt") anchors in $out/anchors_slog2.txt"
