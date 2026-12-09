"""PLT-1: the C dynamics (common/cartpole.c) match host/train/cartpole.py.

Runs build/host/test_cartpole --dump for several scenarios over 5 s of
simulated time (500 control ticks of 10 ms, 10 RK4 substeps each) and checks
that the maximum absolute error is < 1e-6.

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
import math
import subprocess
import sys
import unittest
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "host" / "train"))

from cartpole import CartPole, load_params  # noqa: E402

C_BIN = REPO / "build" / "host" / "test_cartpole"

SCENARIOS = [
    # x, x_dot, theta, theta_dot, u_amp, u_freq
    (0.0, 0.0, 0.05, 0.0, 0.0, 0.0),    # free fall from 0.05 rad (PLT-2 case)
    (0.3, -0.2, 0.3, 0.5, 0.0, 0.0),
    (0.0, 0.0, 0.1, 0.0, 8.0, 1.3),     # sinusoidal forcing
    (-1.0, 0.5, -0.2, -1.0, 10.0, 0.4),
]


class TestCartPoleCvsPython(unittest.TestCase):
    def test_match_5s(self):
        params = load_params()
        plant = CartPole.from_params(params)
        dt = params["plant"]["control_dt"]
        sub = params["plant"]["substeps"]
        steps = int(round(5.0 / dt))
        for sc in SCENARIOS:
            with self.subTest(scenario=sc):
                out = subprocess.run(
                    [str(C_BIN), "--dump", *map(repr, sc), str(steps)],
                    check=True, capture_output=True, text=True,
                ).stdout
                c_traj = np.array([[float(v) for v in line.split()] for line in out.splitlines()])
                x = np.array(sc[:4], dtype=float)
                py = []
                for k in range(steps):
                    u = sc[4] * math.sin(2.0 * math.pi * sc[5] * (k * dt))
                    x = plant.step(x, u, dt, sub)
                    py.append(x)
                err = np.max(np.abs(c_traj - np.array(py)))
                self.assertEqual(c_traj.shape, (steps, 4))
                self.assertLess(err, 1e-6, f"max abs error {err:g}")


if __name__ == "__main__":
    unittest.main()
