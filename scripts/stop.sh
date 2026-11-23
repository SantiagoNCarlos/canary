#!/usr/bin/env bash
# make stop: stop every Canary process on the target (SIGTERM, then SIGKILL).
set -euo pipefail
. "$(dirname "$0")/qnx_env.sh"
require_target
if qssh 10 "test -f $CANARY_DIR/scripts/canary_stop.sh"; then
    qssh 30 "sh $CANARY_DIR/scripts/canary_stop.sh </dev/null"
else
    echo "nothing deployed at $CANARY_DIR"
fi
