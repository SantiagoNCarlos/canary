"""AI-4: behaviour of the demo models (section 4.6).

Needs the trained models (`make models`); skipped if they are missing.
v2 must pass the shadow rollouts, v3 must fail more than 50%, v4 must pass
them (small perturbations) and diverge after the demo kick that ctrl_safe
survives (demo.kick_N, calibrated by host/train/kick_sweep.py).

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
import sys
import unittest
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "host" / "train"))

from batch import BatchCartPole, linear, mlp, run, settled  # noqa: E402
from cartpole import load_params  # noqa: E402
from export_cnry import load  # noqa: E402
from rollouts import success_rate  # noqa: E402

MODELS = REPO / "build" / "models"


@unittest.skipUnless(all((MODELS / f"{v}.cnry").exists() for v in ("v2", "v3", "v4")), "run `make models` first")
class TestDemoModels(unittest.TestCase):
    def setUp(self):
        self.params = load_params()
        self.rho = self.params["shadow"]["rho"]

    def test_v2_passes_rollouts(self):
        rate = success_rate(self.params, load(MODELS / "v2.cnry"), self.rho, 50)
        self.assertGreaterEqual(rate, self.params["shadow"]["r_min"])

    def test_v3_fails_most_rollouts(self):
        rate = success_rate(self.params, load(MODELS / "v3.cnry"), self.rho, 50)
        self.assertLess(rate, 0.5)

    def test_v4_passes_small_perturbations(self):
        rate = success_rate(self.params, load(MODELS / "v4.cnry"), self.rho, 50)
        self.assertGreaterEqual(rate, self.params["shadow"]["r_min"])

    def test_demo_kick_separates_ctrl_safe_from_v4(self):
        d = self.params["demo"]
        plant = BatchCartPole(self.params)
        ticks = int(round(d["kick_ms"] / (1000 * plant.dt)))
        x0 = np.zeros((2, 4))
        kick = (np.array([d["kick_N"], -d["kick_N"]]), ticks)
        safe = run(plant, x0, linear(self.params["lqr"]["K"]), 800, kick=kick)
        v4 = run(plant, x0, mlp(load(MODELS / "v4.cnry")), 800, kick=kick)
        self.assertTrue(np.all(~safe["crashed"] & settled(safe["X"], 0.02, 0.2)))
        self.assertTrue(np.all(v4["crashed"]))
        lo, hi = d["kick_range_N"]
        self.assertTrue(lo < d["kick_N"] < hi)


if __name__ == "__main__":
    unittest.main()
