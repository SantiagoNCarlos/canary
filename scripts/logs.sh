#!/usr/bin/env bash
# make logs: slog2 messages from the Canary buffer sets (all named canary_*).
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
. "$(dirname "$0")/qnx_env.sh"
require_target
N="${N:-60}"
qssh 20 "slog2info 2>/dev/null | grep -E 'canary_' | tail -n $N"
