#!/usr/bin/env bash
# make stop: stop everything Canary left on the target, then check with pidin
# that nothing is left; fail loudly if something is.
#   1. test and demo shells still running /data/canary/scripts/* (a batch cut
#      short leaves them behind, and they would start Canary again);
#   2. the test and probe tools (hostile_ai copies are named ctrl_ai);
#   3. canary_stop.sh: Canary's processes and HAM.
# The cleanup runs from this checkout's copy, fed through stdin, so it works
# before the first deploy and does not depend on what is on the target.
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
. "$(dirname "$0")/qnx_env.sh"
require_target
qssh 60 "CANARY_DIR=$CANARY_DIR sh -s" <<'EOF'
DIR=${CANARY_DIR:-/data/canary}
TOOLS="canary_udprx canary_aiprobe canary_tmoprobe canary_isoprobe canary_bbprobe canary_exec canary_cmd canary_kick canary_stat fake_ai hostile_ai timerlat tmo_minimal envprobe"
# 1. shells running Canary scripts (this one is "sh -s": it never matches)
# (pidin's output is captured first: a filter running alongside pidin would
# match its own arguments)
ps=$(pidin -F "%a %A" 2>/dev/null)
for p in $(echo "$ps" | awk -v d="$DIR/scripts/" 'index($0, d) {print $1}'); do
    kill -9 $p 2>/dev/null
done
# 2. tools
for t in $TOOLS; do slay -f -9 $t >/dev/null 2>&1; done
# 3. Canary and HAM
if [ -f $DIR/scripts/canary_stop.sh ]; then
    sh $DIR/scripts/canary_stop.sh </dev/null
else
    echo "nothing deployed at $DIR"
fi
# check: no process runs anything from $DIR, and none has a Canary name
sleep 0.5
NAMES="plant_sim actuator_drv ctrl_safe supervisor canary_direct telemetry model_mgr blackbox ctrl_ai ham $TOOLS"
ps=$(pidin -F "%a %N %A" 2>/dev/null)
left=$(echo "$ps" | awk -v d="$DIR/" -v names=" $NAMES " '
    NR > 1 && (index($0, d) || index(names, " " $2 " ")) {print}')
if [ -n "$left" ]; then
    echo "STOP FAILED: still running on the target:" >&2
    echo "$left" >&2
    exit 1
fi
echo "target clean: no Canary process left"
EOF
