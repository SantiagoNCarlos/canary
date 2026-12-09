#!/usr/bin/env python3
"""Digital-twin rollouts used to judge a model in shadow (section 4.6, AI-4).

A rollout simulates rollout_steps ticks (2 s) of the nonlinear cart-pole
controlled by the model, from a start state perturbed inside the envelope:
the perturbation is drawn with a random direction and scaled so that
V(x0) = x0^T P x0 = rho_k * c_max, rho_k ~ U(0, rho). It passes if the state
never leaves the safe set used by rule V4:
    V(x) <= c_max,  |theta| <= theta_max,  |x| <= x_max.

The supervisor's shadow evaluator (SUP-5) implements the same test in C with
common/cartpole.c and the rho from params.json ("shadow" section).

Usage: host/.venv/bin/python host/train/rollouts.py build/models/v2.cnry [--rho 0.15] [-n 200]

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cartpole import CartPole, load_params  # noqa: E402
from export_cnry import load  # noqa: E402


class Envelope:
    def __init__(self, params):
        self.P = np.array(params["lqr"]["P"])
        self.c_max = params["lqr"]["c_max"]
        self.theta_max = params["envelope"]["theta_max"]
        self.x_max = params["envelope"]["x_max"]

    def V(self, x):
        return float(x @ self.P @ x)

    def inside(self, x) -> bool:
        return self.V(x) <= self.c_max and abs(x[2]) <= self.theta_max and abs(x[0]) <= self.x_max

    def sample(self, rho: float, rng, base=None):
        """Random direction, V(x0) = rho_k * c_max with rho_k ~ U(0, rho); redrawn
        until x0 is inside the envelope (the box can be tighter than c_max)."""
        while True:
            d = rng.normal(size=4)
            level = rng.uniform(0.0, rho) * self.c_max
            x = d * np.sqrt(level / float(d @ self.P @ d))
            x = x if base is None else base + x
            if self.inside(x):
                return x


def rollout(params, controller, x0, steps=None) -> bool:
    plant = CartPole.from_params(params)
    env = Envelope(params)
    p = params["plant"]
    steps = steps or params["shadow"]["rollout_steps"]
    x = np.asarray(x0, float)
    for _ in range(steps):
        u = float(np.clip(controller(x), -p["u_max"], p["u_max"]))
        x = plant.step(x, u, p["control_dt"], p["substeps"])
        if not env.inside(x):
            return False
    return True


def success_rate(params, controller, rho: float, n: int, seed: int = 0) -> float:
    rng = np.random.default_rng(seed)
    env = Envelope(params)
    ok = sum(rollout(params, controller, env.sample(rho, rng)) for _ in range(n))
    return ok / n


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("model", type=Path)
    ap.add_argument("--rho", type=float, default=None)
    ap.add_argument("-n", type=int, default=200)
    args = ap.parse_args()
    params = load_params()
    rho = args.rho if args.rho is not None else params["shadow"]["rho"]
    model = load(args.model)
    rate = success_rate(params, model, rho, args.n)
    print(f"{args.model.name}: rho={rho} rollouts={args.n} success={rate:.1%}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
