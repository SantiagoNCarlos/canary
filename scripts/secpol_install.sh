#!/usr/bin/env bash
# make secpol: compile image/secpol/canary.pol and install it as the base
# policy of an image built with mkqnximage --secpol=open (ISO-3).
#
# On such an image secpolgenerate starts at boot with
#   -S /data/var/secpol/secpol.bin -c /data/var/secpol/config
# so the policy and the "type canary_ai_t restricted" line both live on /data:
# a policy change needs no image rebuild, only a reboot (secpolgenerate reads
# both at boot only). The config line is appended once (idempotent). The
# target is synced: QEMU is stopped by killing it, and an unsynced write is lost.
#   secpolgenerate: https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/s/secpolgenerate.html
# Usage: secpol_install.sh   (then restart QEMU, see docs/BUILD.md)
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
. "$(dirname "$0")/qnx_env.sh"
cd "$(dirname "$0")/.."
require_target
if ! qssh 20 "test -d /data/var/secpol"; then
    echo "secpol: the image has no /data/var/secpol (built without --secpol=open); nothing installed" >&2
    exit 1
fi
mkdir -p build
secpolcompile -o build/secpol.bin image/secpol/canary.pol
qscp 30 build/secpol.bin "$CANARY_TARGET:/data/var/secpol/secpol.bin"
line=$(grep -v '^#' image/secpol/secpolgenerate.config | grep -v '^$')
qssh 20 "grep -qx '$line' /data/var/secpol/config || { echo '# Canary ISO-3 (image/secpol/secpolgenerate.config)'; echo '$line'; } >> /data/var/secpol/config; sync; sync"
qssh 20 "ls -l /data/var/secpol/secpol.bin; grep -n canary /data/var/secpol/config"
echo "secpol: installed; restart QEMU so that secpolgenerate loads it"
