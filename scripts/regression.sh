#!/usr/bin/env bash
# scripts/regression.sh <label> [sup56_runs=20] [rec_demo_runs=10]: the full
# target regression, following the batch policy (CONTRIBUTING.md rules 11-13).
#   0. make deploy (stop and pidin check before, SHA-256 check after);
#      any failure stops here.
#   1. smoke: one run of every test (test_sup56 and rec_demo through their
#      batch scripts with 1 run, then each single test). The first failure
#      stops the regression: investigate before the batches.
#   2. the batches: test_sup56 x sup56_runs, rec_demo x rec_demo_runs (v4
#      rolled back by rule (c) in every run), each fail-fast.
#   3. only if NONBLOCK lists tests (default: empty, every test blocks):
#      those tests leave the smoke and run here, last. Their result is
#      recorded in summary.txt but does not stop the regression. Use it only
#      for a failure that also happens on the previous release.
# Output: build/exp/<label>/ (one file per test, summary.txt).
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -uo pipefail
cd "$(dirname "$0")/.."
. scripts/qnx_env.sh
label="${1:?usage: regression.sh <label> [sup56_runs] [rec_demo_runs]}"
n56="${2:-20}"; nrd="${3:-10}"
out="build/exp/$label"; mkdir -p "$out"
sum="$out/summary.txt"; : > "$sum"
say() { echo "$*" | tee -a "$sum"; }
stop_here() { say "REGRESSION STOPPED: $*"; exit 1; }
require_target

say "== $(date '+%F %T') regression $label on $CANARY_TARGET ($(git rev-parse --short HEAD)$(git diff --quiet || echo '+dirty'))"
AUTOSTART=0 make -s deploy > "$out/deploy.txt" 2>&1 || { tail -5 "$out/deploy.txt"; stop_here "make deploy failed"; }
say "$(grep -E '^deploy verified' "$out/deploy.txt")"

# a single test passes if it prints at least one PASS line and no FAIL line
single() {
    local t="$1"; shift
    scripts/stop.sh > /dev/null 2>&1 || stop_here "make stop failed before $t"
    qssh 900 "sh $CANARY_DIR/scripts/$t.sh $* </dev/null" > "$out/$t.txt" 2>&1
    local rc=$? p f
    p=$(grep -c '^PASS' "$out/$t.txt"); f=$(grep -c '^FAIL' "$out/$t.txt")
    if [ "$p" -gt 0 ] && [ "$f" -eq 0 ]; then
        say "PASS $t ($p checks)"
    else
        say "FAIL $t ($p passed, $f failed, exit $rc): $(grep '^FAIL' "$out/$t.txt" | head -3 | tr '\n' ' ')"
        return 1
    fi
}
batch() {   # batch <script> <label> <runs>
    "scripts/$1" "$2" "$3" > "$out/$2.log" 2>&1
    local s="build/exp/$2/summary.txt" n p
    n=$(grep -c '^run ' "$s"); p=$(grep -cE '^run [0-9]+: ([0-9]+/[0-9]+ )?PASS' "$s")
    say "$1 x$3: $p/$n PASS$(grep -q 'BATCH STOPPED' "$s" && echo ' (BATCH STOPPED)')"
    [ "$p" -eq "$3" ]
}

say "-- 1. smoke: one run of every test"
batch sup56_batch.sh "${label}_smoke_sup56" 1 || stop_here "smoke test_sup56 failed"
batch rec_demo_batch.sh "${label}_smoke_rd" 1 || stop_here "smoke rec_demo failed"
nonblock=" ${NONBLOCK:-} "
for t in test_review test_kick test_iso1 test_ham1 test_sup8_ham2 test_ham3_sup test_mm3 test_bb test_tmo_starved; do
    case "$nonblock" in *" $t "*) say "($t deferred to section 3, NONBLOCK)"; continue ;; esac
    single "$t" || stop_here "$t failed"
done
single rec_nocanary "$CANARY_DIR/log/nc.log" || stop_here "rec_nocanary (the demo without Canary) failed"

say "-- 2. batches"
batch sup56_batch.sh "${label}_sup56" "$n56" || stop_here "test_sup56 batch"
batch rec_demo_batch.sh "${label}_rd" "$nrd" || stop_here "rec_demo batch"
if [ -n "${NONBLOCK:-}" ]; then
    say "-- 3. non-blocking (NONBLOCK): recorded, do not stop the regression"
    for t in $NONBLOCK; do single "$t" || say "(non-blocking: $t)"; done
fi
scripts/stop.sh > /dev/null 2>&1
say "REGRESSION PASS ($(date '+%T'))$([ -n "${NONBLOCK:-}" ] && echo "; non-blocking: $NONBLOCK")"
