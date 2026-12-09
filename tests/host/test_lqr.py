"""CTL-1: the exported LQR gain stabilizes the nonlinear cart-pole.

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
import sys
import unittest
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "host" / "train"))

from cartpole import CartPole, load_params  # noqa: E402
from lqr import design, envelope_levels, level_recovers, settles  # noqa: E402


class TestLqr(unittest.TestCase):
    def setUp(self):
        self.params = load_params()
        self.K = np.array(self.params["lqr"]["K"])

    def test_exported_gain_is_current(self):
        K, P, _ = design(self.params)
        np.testing.assert_allclose(self.K, K, rtol=1e-9)
        np.testing.assert_allclose(np.array(self.params["lqr"]["P"]), P, rtol=1e-9)

    def test_envelope_levels_are_current(self):
        """c_roa (empirical region of attraction), c_max, c_box, c_in in params.json
        match a fresh computation (section 4.5)."""
        lv = envelope_levels(self.params, np.array(self.params["lqr"]["P"]), self.K)
        for k, v in lv.items():
            self.assertAlmostEqual(self.params["lqr"][k], v, places=9, msg=k)
        self.assertLess(lv["c_in"], lv["c_max"])
        self.assertLess(lv["c_max"], lv["c_roa"])

    def test_recovers_inside_roa_but_not_far_beyond(self):
        """The LQR recovers from states on V = c_max; at 2 c_roa it no longer always does."""
        P = np.array(self.params["lqr"]["P"])
        self.assertTrue(level_recovers(self.params, self.K, P, self.params["lqr"]["c_max"], 300, 5.0, seed=99))
        self.assertFalse(level_recovers(self.params, self.K, P, 2 * self.params["lqr"]["c_roa"], 300, 5.0, seed=99))

    def test_stabilizes_from_0_3_rad(self):
        ok, _, _ = settles(self.params, self.K, [0.0, 0.0, 0.3, 0.0])
        self.assertTrue(ok)

    def test_rejects_5N_kick(self):
        """A 5 N impulse for 100 ms on top of the LQR command (CTL-2 scenario)."""
        p = self.params["plant"]
        plant = CartPole.from_params(self.params)
        x = np.zeros(4)
        for k in range(1000):
            u = float(np.clip(-self.K @ x, -p["u_max"], p["u_max"]))
            kick = 5.0 if 100 <= k < 110 else 0.0
            x = plant.step(x, u + kick, p["control_dt"], p["substeps"])
            self.assertLess(abs(x[2]), p["theta_limit"])
            self.assertLess(abs(x[0]), p["x_limit"])
        self.assertLess(abs(x[2]), 0.01)


if __name__ == "__main__":
    unittest.main()
