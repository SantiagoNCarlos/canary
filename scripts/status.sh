#!/usr/bin/env bash
# make status: /dev/canary/status (once model_mgr exists), shm status, and the
# Canary processes with their priorities.
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
. "$(dirname "$0")/qnx_env.sh"
require_target
pat=$(echo "$CANARY_PROCS" | tr ' ' '|')
W="${W:-2}"
qssh 20 "W=$W; if [ -e /dev/canary/status ]; then cat /dev/canary/status; else echo '(no /dev/canary/status yet, shm snapshot:)'; [ -x $CANARY_DIR/bin/canary_stat ] && timeout -s KILL 5 $CANARY_DIR/bin/canary_stat -w \${W:-0}; fi
echo '--- processes (pid tid name prio state)'
pidin -F '%a %b %N %p %J' | grep -E '$pat' | grep -v grep || echo '(no canary processes running)'
for f in $CANARY_DIR/log/*.log; do [ -f \"\$f\" ] && { echo \"--- tail \$f\"; tail -n 5 \"\$f\"; }; done; true"
