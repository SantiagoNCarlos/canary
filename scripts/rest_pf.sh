#!/usr/bin/env bash
# scripts/rest_pf.sh [seconds]: Canary at rest (v2 active, no kicks) on
# $CANARY_TARGET for <seconds> (default 300). Prints the platform faults per
# minute and the supervisor's wake-up lateness line (max and histogram) at the
# start and at the end of the window (the window's histogram is the
# difference), then stops the system.
#   e.g. scripts/rest_pf.sh 300 ; CANARY_TARGET=qnx-kvm scripts/rest_pf.sh 300
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -uo pipefail
. "$(dirname "$0")/qnx_env.sh"
secs="${1:-300}"
require_target
qssh $((secs + 120)) "cd $CANARY_DIR && sh scripts/canary_stop.sh >/dev/null 2>&1; AI=v2 SUP_ARGS='-a v2' sh scripts/canary_start.sh >/dev/null; sleep 5
pf() { grep -o ' platform_faults=[0-9]*' /dev/canary/status | head -1 | cut -d= -f2; }
a=\$(pf); echo \"start: \$(grep -o 'platform_faults=.*' /dev/canary/status | head -1)\"; sleep $secs; b=\$(pf)
echo \"target $CANARY_TARGET: $secs s at rest, platform faults \$((b - a)) (\$(( (b - a) * 60 / $secs )) per minute)\"
echo \"end:   \$(grep -o 'platform_faults=.*' /dev/canary/status | head -1)\"
grep -o 'period_us.*' /dev/canary/status | head -1
sh scripts/canary_stop.sh >/dev/null 2>&1"
