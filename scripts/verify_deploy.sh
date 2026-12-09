#!/usr/bin/env bash
# make verify-deploy: check that the target runs exactly what this checkout
# built. SHA-256 of every binary given, the HAM files (HAM_FILES), the target
# scripts and the models, here and on the target (openssl, in the image).
# Exit 1, listing each file that differs or is missing, if anything does not
# match. make deploy runs it after copying; the batch scripts run it before
# starting, so they never test whatever happens to be on the target.
# Usage: [HAM_FILES=...] verify_deploy.sh <binary>...
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -uo pipefail
. "$(dirname "$0")/qnx_env.sh"
cd "$(dirname "$0")/.."
declare -A want
add() { want["$1"]=$(sha256sum < "$2" | cut -d' ' -f1); }
for f in "$@"; do add "bin/$(basename "$f")" "$f"; done
for f in ${HAM_FILES:-}; do
    [ -f "$f" ] || continue
    case "$f" in *.so*) add "lib/$(basename "$f")" "$f" ;; *) add "bin/$(basename "$f")" "$f" ;; esac
done
for f in target/scripts/*.sh; do add "scripts/$(basename "$f")" "$f"; done
shopt -s nullglob
for f in build/models/*.cnry; do add "models/$(basename "$f")" "$f"; done
if [ "${#want[@]}" -eq 0 ]; then
    echo "verify_deploy: nothing to check" >&2
    exit 1
fi
got=$(qssh 60 "cd $CANARY_DIR && openssl dgst -sha256 -r ${!want[*]} 2>/dev/null")
declare -A have
while read -r h p; do have["${p#\*}"]="$h"; done <<< "$got"
bad=0
for p in "${!want[@]}"; do
    if [ -z "${have[$p]:-}" ]; then
        echo "DEPLOY MISMATCH: $CANARY_DIR/$p missing on $CANARY_TARGET" >&2; bad=$((bad + 1))
    elif [ "${have[$p]}" != "${want[$p]}" ]; then
        echo "DEPLOY MISMATCH: $CANARY_DIR/$p on $CANARY_TARGET differs from the local build" >&2; bad=$((bad + 1))
    fi
done
if [ "$bad" -gt 0 ]; then
    echo "DEPLOY VERIFICATION FAILED: $bad of ${#want[@]} files differ (run make deploy)" >&2
    exit 1
fi
echo "deploy verified: ${#want[@]} files on $CANARY_TARGET:$CANARY_DIR match the local build (SHA-256)"
