#!/usr/bin/env bash
# make status: /dev/canary/status (once model_mgr exists), shm status, and the
# Canary processes with their priorities.
set -euo pipefail
. "$(dirname "$0")/qnx_env.sh"
require_target
pat=$(echo "$CANARY_PROCS" | tr ' ' '|')
qssh 20 "if [ -e /dev/canary/status ]; then cat /dev/canary/status; else echo '(no /dev/canary/status yet)'; fi
echo '--- processes (pid tid name prio state)'
pidin -F '%a %b %N %p %J' | grep -E '$pat' | grep -v grep || echo '(no canary processes running)'
for f in $CANARY_DIR/log/*.log; do [ -f \"\$f\" ] && { echo \"--- tail \$f\"; tail -n 5 \"\$f\"; }; done; true"
