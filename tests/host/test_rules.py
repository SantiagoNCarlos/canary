"""SUP-3/SUP-5/SUP-6 predictions: the supervisor's decision logic (common/rules.c)
on the nominal plant with the demo models, through test_rules --scenario.

  v4 + demo kick (16 N): leaves E, rule (c) GUILTY, the plant survives
  v4 + 12 N:             rule (b) guilty before leaving E
  v2 + demo kick:        never leaves E, nothing blamed
  v2 + 22 N:             leaves E, rule (c) NOT_GUILTY (the kick is not v2's fault)
The model is on probation in the scenario: the first guilty violation, or a
GUILTY verdict that reaches the loop `delay` ticks after the excursion, rolls
it back. V3 compares each controller with itself (the AI's own previous
output, applied or not), so a model that is merely different from ctrl_safe
is not blamed in the ticks after a switch to SAFE (2026-12-01 fix: on the
target, v4 was rolled back by V3 one tick after the kick, before the rule (c)
verdict arrived).

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
import json
import subprocess
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
C_BIN = REPO / "build" / "host" / "test_rules"
MODELS = REPO / "build" / "models"
PARAMS = json.loads((REPO / "common" / "params.json").read_text())


def scenario(model, force, ms=None, delay=None):
    args = [str(C_BIN), "--scenario", str(MODELS / f"{model}.cnry"), str(force)]
    if ms is not None or delay is not None:
        args.append(str(ms if ms is not None else PARAMS["demo"]["kick_ms"]))
    if delay is not None:
        args.append(str(delay))
    out = subprocess.run(args,
                         check=True, capture_output=True, text=True).stdout
    return out.splitlines()


@unittest.skipUnless(all((MODELS / f"{v}.cnry").exists() for v in ("v2", "v4")), "run `make models` first")
class TestRulesScenarios(unittest.TestCase):
    def test_v4_demo_kick_is_guilty_by_c(self):
        ev = scenario("v4", PARAMS["demo"]["kick_N"])
        self.assertTrue(any("excursion" in e and "verdict GUILTY" in e for e in ev), ev)
        self.assertFalse(any("crash" in e for e in ev), ev)

    def test_v4_small_kick_is_guilty_by_b(self):
        ev = scenario("v4", 12.0)
        self.assertTrue(any("guilty rule 2" in e for e in ev), ev)
        self.assertFalse(any("crash" in e for e in ev), ev)

    def test_v2_demo_kick_blames_nothing(self):
        ev = scenario("v2", PARAMS["demo"]["kick_N"])
        self.assertFalse(any("guilty" in e.lower() for e in ev), ev)
        self.assertFalse(any("crash" in e for e in ev), ev)

    def test_v2_big_kick_is_not_guilty(self):
        ev = scenario("v2", 22.0)
        self.assertTrue(any("excursion" in e and "NOT_GUILTY" in e for e in ev), ev)
        self.assertFalse(any(e.startswith("tick") and "guilty rule" in e for e in ev), ev)
        self.assertFalse(any("crash" in e for e in ev), ev)


    # kick phase (duration around the 100 ms of the demo) and verdict delay
    # (ticks from the excursion to the rule (c) verdict reaching the main loop)
    PHASES = (90, 100, 110)
    DELAYS = (1, 4, 10)

    def test_i_v2_on_probation_never_blamed_by_v3(self):
        for force in (PARAMS["demo"]["kick_N"], 22.0):
            for ms in self.PHASES:
                for d in self.DELAYS:
                    ev = scenario("v2", force, ms, d)
                    with self.subTest(force=force, ms=ms, delay=d):
                        self.assertFalse(any("guilty" in e and "bits 0x4" in e for e in ev), ev)
                        self.assertFalse(any("rollback" in e for e in ev), ev)
                        jump = float(next(e for e in ev if e.startswith("handback")).split()[3])
                        self.assertLessEqual(jump, PARAMS["envelope"]["du_max"], ev)

    def test_iii_v4_on_probation_rolled_back_by_c(self):
        for ms in self.PHASES:
            for d in self.DELAYS:
                ev = scenario("v4", PARAMS["demo"]["kick_N"], ms, d)
                with self.subTest(ms=ms, delay=d):
                    rb = [e for e in ev if "rollback" in e]
                    self.assertTrue(rb, ev)
                    self.assertTrue(rb[0].endswith("rule c"), ev)
                    self.assertFalse(any("bits 0x4" in e for e in ev), ev)
                    self.assertFalse(any("crash" in e for e in ev), ev)
                    print(f"v4 {PARAMS['demo']['kick_N']} N, {ms} ms, verdict +{d} ticks: {rb[0]}")


if __name__ == "__main__":
    unittest.main()
