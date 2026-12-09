#!/usr/bin/env bash
# make start: launch the Canary system in the background on the target.
# canary_start.sh detaches every process, so this returns immediately.
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
. "$(dirname "$0")/qnx_env.sh"
require_target
qssh 30 "PLANT_ARGS='${PLANT_ARGS:-}' SUP_ARGS='${SUP_ARGS:-}' AI='${AI:-}' sh $CANARY_DIR/scripts/canary_start.sh </dev/null"
