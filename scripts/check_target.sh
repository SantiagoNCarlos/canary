#!/usr/bin/env bash
# make check-target: fail fast (and tell the human what to do) if QEMU is down.
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
. "$(dirname "$0")/qnx_env.sh"
require_target
echo "target ok ($CANARY_TARGET)"
