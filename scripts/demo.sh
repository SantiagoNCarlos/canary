#!/usr/bin/env bash
# make demo: run the on-target demo script with a timeout and print PASS/FAIL.
# Until TST-2 exists this is a smoke test: start, wait, check that every
# started process is still alive, stop.
set -uo pipefail
. "$(dirname "$0")/qnx_env.sh"
require_target
T="${T:-30}"
if qssh 10 "test -f $CANARY_DIR/scripts/canary_demo.sh"; then
    out=$(qssh $((T + 30)) "sh $CANARY_DIR/scripts/canary_demo.sh $T </dev/null 2>&1")
else
    out="canary_demo.sh not deployed"
fi
echo "$out"
if echo "$out" | tail -n 1 | grep -q '^PASS'; then echo "DEMO: PASS"; exit 0; fi
echo "DEMO: FAIL"; exit 1
