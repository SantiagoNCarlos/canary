#!/usr/bin/env python3
"""Rule (c) twin traces for the dashboard, from a black box dump.

For each excursion in the dump, take the state the supervisor judged (the
tick record's x, the same x the eval thread gets), check that its V matches
the excursion event, and rerun the twin with the supervisor's own code:
build/host/test_rules --twin (common/rules.c, rules_step_limits for
verdict_steps ticks, then rules_recovered) with the model that was active.
The verdict must match the VERDICT event the supervisor wrote, or the trace
is not kept. The output is the JSON that dashboard.py serves at /twin.

Usage: host/dashboard/twin_trace.py DUMP.bin --models build/models --out RECORDING.twin.json

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
from __future__ import annotations

import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "host"))
import bbverify  # noqa: E402  (the dump layout lives there)

TWIN_BIN = ROOT / "build" / "host" / "test_rules"
EV_EXCURSION, EV_VERDICT = 3, 4
VERDICTS = ["NOT_GUILTY", "GUILTY", "INCIDENT", "INCONCLUSIVE"]


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def records(path: Path) -> list[dict]:
    data = path.read_bytes()
    n = (len(data) - bbverify.HDR.size) // bbverify.REC_SIZE
    off = bbverify.HDR.size
    return [bbverify.parse(data[off + i * bbverify.REC_SIZE: off + (i + 1) * bbverify.REC_SIZE]) for i in range(n)]


def run_twin(model: Path, x0) -> dict:
    out = subprocess.run([str(TWIN_BIN), "--twin", str(model)] + [repr(v) for v in x0],
                         check=True, capture_output=True, text=True).stdout.split("\n")
    head = out[0].split()
    t = {"V0": float(head[6]), "c_roa": float(head[8]), "c_max": float(head[10]), "steps": int(head[12]),
         "dt": float(head[14]), "ai": {"V": [], "theta": [], "x": [], "limit_at": None}, "lqr": {"V": [], "theta": [], "x": [], "limit_at": None}}
    for line in out[1:]:
        f = line.split()
        if len(f) == 9 and f[0] in ("ai", "lqr"):
            c = t[f[0]]
            c["x"].append(float(f[2])); c["theta"].append(float(f[4])); c["V"].append(float(f[6]))
            if f[8] == "1":
                c["limit_at"] = int(f[1])
        elif len(f) == 3 and f[1] == "recovered":
            t[f[0]]["recovered"] = f[2] == "1"
        elif len(f) == 2 and f[0] == "verdict":
            t["verdict"] = f[1]
    return t


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("dump")
    ap.add_argument("--models", default=str(ROOT / "build" / "models"))
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    if not TWIN_BIN.exists():
        sys.exit(f"{TWIN_BIN} missing: run `make test` (or make {TWIN_BIN.relative_to(ROOT)}) first")
    dump = Path(args.dump)
    recs = records(dump)
    ticks = {r["tick"]: r for r in recs if r["type"] == 1}
    verdicts = [r["ev"] for r in recs if r["type"] == 2 and r["ev"]["type"] == EV_VERDICT and r["ev"]["rule"] == 3]
    traces = []
    for r in recs:
        ev = r["ev"]
        if r["type"] != 2 or ev["type"] != EV_EXCURSION or ev["tick"] in [t["tick"] for t in traces]:
            continue
        tick, ver = ev["tick"], ev["ver"]
        rec = ticks.get(tick)
        if rec is None:
            print(f"excursion at tick {tick}: no tick record in the dump, skipped", file=sys.stderr)
            continue
        model = Path(args.models) / f"{ver}.cnry"
        t = run_twin(model, rec["x"])
        if abs(t["V0"] - ev["value"]) > 1e-3 * max(1.0, ev["value"]):
            print(f"excursion at tick {tick}: V(x) {t['V0']:.3f} != event {ev['value']:.3f}, skipped", file=sys.stderr)
            continue
        # the supervisor's verdict on this excursion: the first rule (c) verdict after it, same model
        sv = next((v for v in verdicts if v["ver"] == ver and abs(v["value"] - ev["value"]) < 1e-6), None)
        if sv is None or VERDICTS[sv["bits"] & 3] != t["verdict"]:
            print(f"excursion at tick {tick}: twin says {t['verdict']}, supervisor said "
                  f"{VERDICTS[sv['bits'] & 3] if sv else 'nothing'}, skipped", file=sys.stderr)
            continue
        t.update({"tick": tick, "ver": ver, "x0": list(rec["x"]), "supervisor_verdict": VERDICTS[sv["bits"] & 3],
                  "model": model.name, "model_sha256": sha256(model)})
        traces.append(t)
        print(f"tick {tick} {ver}: V(x0) {t['V0']:.3f}, twin {t['verdict']} (supervisor {t['supervisor_verdict']}); "
              f"{ver} ends at V {t['ai']['V'][-1]:.0f}, ctrl_safe at {t['lqr']['V'][-1]:.0f}, c_roa {t['c_roa']:.0f}")
    out = {"source": {"dump": dump.name, "dump_sha256": sha256(dump), "twin": "build/host/test_rules --twin (common/rules.c)"},
           "traces": traces}
    Path(args.out).write_text(json.dumps(out, indent=1) + "\n")
    print(f"{args.out}: {len(traces)} trace(s)")
    return 0 if traces else 1


if __name__ == "__main__":
    sys.exit(main())
