"""SUP-3/SUP-5/SUP-6 predictions: the supervisor's decision logic (common/rules.c)
on the nominal plant with the demo models, through test_rules --scenario.

  v4 + demo kick (16 N): leaves E, rule (c) GUILTY, the plant survives
  v4 + 12 N:             rule (b) guilty before leaving E
  v2 + demo kick:        never leaves E, nothing blamed
  v2 + 22 N:             leaves E, rule (c) NOT_GUILTY (the kick is not v2's fault)

Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
"""
import json
import subprocess
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
C_BIN = REPO / "build" / "host" / "test_rules"
MODELS = REPO / "build" / "models"
PARAMS = json.loads((REPO / "common" / "params.json").read_text())


def scenario(model, force):
    out = subprocess.run([str(C_BIN), "--scenario", str(MODELS / f"{model}.cnry"), str(force)],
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


if __name__ == "__main__":
    unittest.main()
