#!/usr/bin/env bash
# make run BIN=<name> ARGS=... T=<sec>: run one deployed binary with a hard
# timeout on both sides and print its output. Exit status is the binary's
# (124/137 means it was killed by the timeout).
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -uo pipefail
. "$(dirname "$0")/qnx_env.sh"
bin="$1"; t="$2"; shift 2
require_target
qssh $((t + 10)) "cd $CANARY_DIR && timeout -s KILL $t ./bin/$bin $* </dev/null 2>&1"
