#!/usr/bin/env bash
# scripts/rec_demo_batch.sh <label> [runs]: run target/scripts/rec_demo.sh
# <runs> times (default 10) on $CANARY_TARGET. Per run: the rule that caught v4
# on probation, the guilty counters, whether every event reached the recorded
# telemetry, blamed V1 and platform faults. Output in build/exp/<label>/.
#   e.g. CANARY_TARGET=qnx-kvm scripts/rec_demo_batch.sh kvm_rd 10
# RD_ARGS is passed to rec_demo.sh before the output file (e.g. RD_ARGS=--warmup).
# A run passes if v4 is rolled back by a rule in RD_RULE (default "b|c"), the
# plant never crashed, every event reached the telemetry and no V1 was blamed;
# the rule that acted is in the report. The build must be deployed
# (checked). Run 1 is the smoke run; fail-fast: batch_stop in qnx_env.sh.
#
# SPDX-FileCopyrightText: 2026 Santiago Carlos
# SPDX-License-Identifier: Apache-2.0
set -uo pipefail
cd "$(dirname "$0")/.."
. scripts/qnx_env.sh
require_target
require_deployed
out=build/exp/$1; mkdir -p $out; : > $out/summary.txt
nfail=0
for i in $(seq 1 ${2:-10}); do
  qssh 300 "sh /data/canary/scripts/rec_demo.sh ${RD_ARGS:-} /data/canary/log/rd.log" > $out/run_$i.txt 2>&1
  qscp 60 $CANARY_TARGET:/data/canary/log/rd.log $out/rd_$i.log; qscp 30 $CANARY_TARGET:/data/canary/log/rd.log.status $out/rd_$i.status
  python3 - $out $i >> $out/summary.txt <<'PY'
import os, sys, re, collections
sys.path.insert(0, "host/dashboard")
import dashboard as D
d, i = sys.argv[1], sys.argv[2]
st = open(f"{d}/rd_{i}.status").read()
lines = [l.strip() for l in open(f"{d}/rd_{i}.log", errors="replace")]
RULE = {0: "-", 1: "a", 2: "b", 3: "c", 4: "rollouts", 5: "lost"}
BITS = {1: "V1", 2: "V2", 4: "V3", 8: "V4", 16: "OUT"}
rb = set()
for l in lines:
    if l.startswith("CNRYE") and " type=7 " in l:
        f = dict(p.split("=", 1) for p in l.split()[1:])
        bits = "+".join(n for b, n in BITS.items() if int(f["bits"]) & b) or "-"
        rb.add((int(f["tick"]), f["ver"], RULE.get(int(f["rule"]), f["rule"]), bits))
g = re.search(r"guilty a=(\d+) b=(\d+) c=(\d+)", st)
m = D.Model("replay", 0.01)
for l in lines:
    D.feed(m, l)
evs = [e for e in m.events if e["kind"] == "EV"]
last = [l for l in lines if l.startswith("CNRY3") and " evn=" in l][-1]
evn = int(re.search(r"evn=(\d+)", last).group(1))
v1 = re.search(r"v1_blamed=(\d+)", st)
pf = re.search(r"platform_faults=(\d+)", st)
# a run passes when v4 is rolled back by one of the rules in RD_RULE (default
# "b|c": on probation both catch v4, see SUP-6 in docs/REQUIREMENTS.md), the plant
# never crashed, every event reached the recorded telemetry and no V1 was
# blamed. Which rule acted is reported, as information.
want = set(os.environ.get("RD_RULE", "b|c").split("|"))
crashed = re.search(r"^plant:.*flags=\S*CRASHED", st, re.M) is not None
ok = (any(r[1] == "v4" and r[2] in want for r in rb) and not crashed and len(evs) == evn
      and v1 is not None and v1.group(1) == "0")
print(f"run {i}: {'PASS' if ok else 'FAIL'} v4 rollback {sorted(rb)} guilty a/b/c={g.groups() if g else '?'} "
      f"dashboard events {len(evs)}/{evn} sent; v1_blamed={v1.group(1) if v1 else '?'} pf={pf.group(1) if pf else '?'} "
      f"datagrams {len(lines)}")
PY
  tail -1 $out/summary.txt
  tail -1 $out/summary.txt | awk '{exit $3 == "PASS"}' && nfail=$((nfail + 1))
  if batch_stop "$i" "$nfail"; then echo "BATCH STOPPED after run $i" >> $out/summary.txt; break; fi
done
