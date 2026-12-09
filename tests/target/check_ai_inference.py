#!/usr/bin/env python3
"""AI-3 acceptance: ctrl_ai on QNX gives the same output as Python (< 1e-4)
on 1000 random states.

    python check_ai_inference.py gen   > states.txt     # seeded random states
    (on QNX) canary_aiprobe -n v2 < states.txt > out.txt
    python check_ai_inference.py check build/models/v2.cnry < out.txt

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
import sys
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "host" / "train"))
from export_cnry import load  # noqa: E402


def states():
    rng = np.random.default_rng(2026)
    return rng.uniform([-2, -3, -0.6, -3], [2, 3, 0.6, 3], size=(1000, 4))


def main():
    if sys.argv[1] == "gen":
        for row in states():
            print(" ".join(repr(float(v)) for v in row))
        return 0
    model = load(sys.argv[2])
    u_qnx = np.array([float(line) for line in sys.stdin if line.strip()])
    u_py = model.forward(states())
    if u_qnx.shape != u_py.shape:
        print(f"FAIL: got {u_qnx.shape[0]} answers, expected {u_py.shape[0]}")
        return 1
    err = float(np.max(np.abs(u_qnx - u_py)))
    print(f"{len(u_qnx)} states, max |u_qnx - u_python| = {err:.3g} N")
    print("PASS" if err < 1e-4 else "FAIL")
    return 0 if err < 1e-4 else 1


if __name__ == "__main__":
    sys.exit(main())
