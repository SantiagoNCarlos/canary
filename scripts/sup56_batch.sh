#!/usr/bin/env bash
# scripts/sup56_batch.sh <label> [runs] [extra env]: run DEPLOY=1 test_sup56.sh
# <runs> times (default 20) on the target and summarise each run: checks
# passed, the rule that caught v4 on probation, blamed V1, platform faults,
# AI replies slower than 1/2 ms and timeouts. Output in build/exp/<label>/
# (run_N.txt, stat_N.txt, summary.txt). The target must already have the
# build under test deployed (make deploy; checked, else nothing runs). Run 1
# is the smoke run; fail-fast: see batch_stop in qnx_env.sh (MAX_FAIL).
#   e.g. scripts/sup56_batch.sh before 20 ; scripts/sup56_batch.sh after 20
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -uo pipefail
. "$(dirname "$0")/qnx_env.sh"
label="$1"; runs="${2:-20}"; extra="${3:-}"
out="build/exp/$label"
mkdir -p "$out"
require_target
require_deployed
: > "$out/summary.txt"
nfail=0
for i in $(seq 1 "$runs"); do
    qssh 300 "$extra DEPLOY=1 STATFILE=/tmp/sup56_stat.txt sh $CANARY_DIR/scripts/test_sup56.sh" > "$out/run_$i.txt" 2>&1
    qscp 30 "$CANARY_TARGET:/tmp/sup56_stat.txt" "$out/stat_$i.txt" 2>/dev/null || : > "$out/stat_$i.txt"
    python3 - "$out" "$i" >> "$out/summary.txt" <<'EOF'
import re, sys
d, i = sys.argv[1], sys.argv[2]
run = open(f"{d}/run_{i}.txt", errors="replace").read()
st = open(f"{d}/stat_{i}.txt", errors="replace").read()
ok, n = run.count("PASS: "), run.count("PASS: ") + run.count("FAIL: ")
res = "PASS" if "RESULT: PASS" in run else "FAIL"
rb = re.findall(r"ROLLBACK\s+v4\s+(\S+) \(([^)]*)\)", st)
g = lambda k: (re.search(k + r"=(\d+)", st) or [None, "?"])[1]
h = re.search(r"ai_rtt_hist\[<0.1ms (\d+) <0.25 (\d+) <0.5 (\d+) <1 (\d+) <2 (\d+) <3 (\d+) timeout (\d+)\]", st)
hist = [int(x) for x in h.groups()] if h else []
tot = sum(hist) or 1
slow1 = sum(hist[4:]) if hist else -1
slow2 = sum(hist[5:]) if hist else -1
fails = "; ".join(l[6:] for l in run.splitlines() if l.startswith("FAIL: "))
print(f"run {i}: {ok}/{n} {res} v4_rule={','.join(f'{a}({b})' for a, b in rb) or '-'} v1_blamed={g('v1_blamed')} "
      f"pf={g('platform_faults')} ai>=1ms={slow1} ai>=2ms={slow2} timeouts={hist[6] if hist else -1} "
      f"replies={tot}{' FAIL: ' + fails if fails else ''}")
EOF
    tail -1 "$out/summary.txt"
    tail -1 "$out/summary.txt" | awk '{exit $4 == "PASS"}' && nfail=$((nfail + 1))
    if batch_stop "$i" "$nfail"; then echo "BATCH STOPPED after run $i" >> "$out/summary.txt"; break; fi
done
python3 - "$out" <<'EOF' | tee -a "$out/summary.txt"
import re, sys
rows = open(f"{sys.argv[1]}/summary.txt").read().splitlines()
rows = [r for r in rows if r.startswith("run ")]
num = lambda k: [int(m.group(1)) for r in rows for m in [re.search(k + r"=(-?\d+)", r)] if m]
p = sum("PASS" in r.split()[3] for r in rows)
s = lambda k: sum(num(k))
rep = s("replies") or 1
print(f"TOTAL {len(rows)} runs: {p} PASS; v1_blamed {s('v1_blamed')}; platform faults {s('pf')}; "
      f"AI replies >= 1 ms {s('ai>=1ms')} ({1e4 * s('ai>=1ms') / rep:.0f} per 10k), >= 2 ms {s('ai>=2ms')} "
      f"({1e4 * s('ai>=2ms') / rep:.0f} per 10k), timeouts {s('timeouts')}")
EOF
