"""AI-4 (partial): behaviour of the demo models in digital-twin rollouts.

Needs the trained models (`make models`); skipped if they are missing.
v2 must pass, v3 must fail more than 50%. The v4 requirement (pass small,
fail large perturbations) is not met yet, see docs/SESSION_LOG.md.

Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
"""
import sys
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "host" / "train"))

from cartpole import load_params  # noqa: E402
from export_cnry import load  # noqa: E402
from rollouts import success_rate  # noqa: E402

MODELS = REPO / "build" / "models"


@unittest.skipUnless((MODELS / "v2.cnry").exists() and (MODELS / "v3.cnry").exists(), "run `make models` first")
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


if __name__ == "__main__":
    unittest.main()
