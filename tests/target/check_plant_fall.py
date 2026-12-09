#!/usr/bin/env python3
"""PLT-2 acceptance: plant_sim on QNX with u = 0 and theta0 = 0.05 falls like
the Python simulation.

    make run BIN=plant_sim T=10 ARGS="-t 0.05 -n 120" | \
        host/.venv/bin/python tests/target/check_plant_fall.py

Reads plant_sim's test-mode trajectory ("tick x xd th thd" lines) from stdin
and compares every tick until the plant reports a crash (|theta| > pi/2,
after which plant_sim freezes the state).

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
import sys
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "host" / "train"))
from cartpole import CartPole, load_params  # noqa: E402


def main():
    params = load_params()
    p = params["plant"]
    plant = CartPole.from_params(params)
    rows = []
    for line in sys.stdin:
        parts = line.split()
        if len(parts) == 5 and parts[0].isdigit():
            rows.append([float(v) for v in parts[1:]])
    if not rows:
        print("FAIL: no trajectory on stdin")
        return 1
    qnx = np.array(rows)
    x = np.array([0.0, 0.0, 0.05, 0.0])
    worst = 0.0
    n = 0
    for k in range(len(qnx)):
        x = plant.step(x, 0.0, p["control_dt"], p["substeps"])
        worst = max(worst, float(np.max(np.abs(qnx[k] - x))))
        n += 1
        if abs(x[0]) > p["x_limit"] or abs(x[2]) > p["theta_limit"]:
            break
    t_fall = n * p["control_dt"]
    print(f"compared {n} ticks ({t_fall:.2f} s, until the pole passed pi/2), max abs error {worst:.3g}")
    if worst < 1e-6:
        print("PASS")
        return 0
    print("FAIL")
    return 1


if __name__ == "__main__":
    sys.exit(main())
