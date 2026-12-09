#!/usr/bin/env bash
# make deploy: copy binaries, target scripts and models to $CANARY_DIR on the target.
# Usage: [AUTOSTART=1|0] deploy.sh <binary>...
#   Stops everything on the target first (scripts/stop.sh), and checks the
#   SHA-256 of every file copied afterwards (scripts/verify_deploy.sh): any
#   failure stops the deploy with a non-zero exit.
#   AUTOSTART=1 writes /data/canary/autostart (AI=v2 SUP_ARGS="-a v2"): an image
#   built with scripts/mkimage.sh then starts Canary at boot (ENV-4);
#   AUTOSTART=0 removes it; unset leaves it as it is.
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
. "$(dirname "$0")/qnx_env.sh"
cd "$(dirname "$0")/.."
require_target
# nothing from an earlier run may be left: a busy binary is not replaced, and a
# leftover test shell could start the old build again (scripts/stop.sh fails
# loudly if anything survives)
scripts/stop.sh
qssh 20 "mkdir -p $CANARY_DIR/bin $CANARY_DIR/scripts $CANARY_DIR/models $CANARY_DIR/bb $CANARY_DIR/log $CANARY_DIR/lib"
# Per-target settings read by canary_start.sh: the telemetry destination of
# TARGET. telemetry.targets.<TARGET> from params.json, overridden by the
# git-ignored common/params.local.json (addresses of the user's own network),
# else the compiled-in default.
tel_args=$(python3 -c '
import json, os, sys
target = sys.argv[1]
t = json.load(open("common/params.json"))["telemetry"]
o = dict(t.get("targets", {}).get(target, {}))
if os.path.exists("common/params.local.json"):
    loc = json.load(open("common/params.local.json")).get("telemetry", {}).get("targets", {})
    o.update(loc.get(target, {}))
if target != "tcg" and "host" not in o:
    sys.stderr.write("note: no telemetry host for TARGET=%s in common/params.local.json; using %s, "
                     "the machine that runs QEMU (right if the dashboard runs there too; see docs/BUILD.md)\n"
                     % (target, t["host"]))
print("-h %s -p %s" % (o.get("host", t["host"]), o.get("port", t["port"])))
' "${TARGET:-kvm}")
qssh 20 "echo 'TEL_ARGS=\"$tel_args\"' > $CANARY_DIR/target.env"
echo "target.env: TEL_ARGS=\"$tel_args\" (TARGET=${TARGET:-kvm})"
if [ "$#" -gt 0 ]; then
    qscp 120 "$@" "$CANARY_TARGET:$CANARY_DIR/bin/"
fi
# HAM from the SDP (not in the image). HAM_FILES is set by the Makefile.
ham_n=0
for f in ${HAM_FILES:-}; do
    if [ ! -f "$f" ]; then
        echo "warning: $f missing (install com.qnx.qnx800.target.os_services.ham)" >&2
        continue
    fi
    case "$f" in
    *.so*) qscp 60 "$f" "$CANARY_TARGET:$CANARY_DIR/lib/" ;;
    *)     qscp 60 "$f" "$CANARY_TARGET:$CANARY_DIR/bin/" ;;
    esac
    ham_n=$((ham_n + 1))
done
qscp 60 target/scripts/*.sh "$CANARY_TARGET:$CANARY_DIR/scripts/"
shopt -s nullglob
models=(build/models/*.cnry)
if [ "${#models[@]}" -gt 0 ]; then
    qscp 60 "${models[@]}" "$CANARY_TARGET:$CANARY_DIR/models/"
else
    echo "warning: no models in build/models: run make models (the demo and most tests need v2, v3, v4)" >&2
fi
case "${AUTOSTART:-}" in
1) qssh 20 "printf 'AI=v2\nSUP_ARGS=\"-a v2\"\n' > $CANARY_DIR/autostart"; echo "autostart: on (AI=v2 SUP_ARGS=\"-a v2\")" ;;
0) qssh 20 "rm -f $CANARY_DIR/autostart"; echo "autostart: off" ;;
esac
# sync: nothing stays in the cache if QEMU is stopped right after a deploy
qssh 30 "chmod 755 $CANARY_DIR/bin/* $CANARY_DIR/scripts/*.sh; sync"
# every file on the target must be the one built here (fails loudly otherwise)
HAM_FILES="${HAM_FILES:-}" scripts/verify_deploy.sh "$@"
echo "deployed $# binaries and $ham_n HAM files to $CANARY_TARGET:$CANARY_DIR"
