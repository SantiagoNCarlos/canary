#!/usr/bin/env python3
"""AI-1: behaviour cloning of the LQR into a 4-32-32-1 tanh MLP.

The teacher is the saturated LQR u = clip(-K x, +/- u_max) from params.json.
Training states mix (a) a wide uniform box around upright and (b) states
visited by noisy closed-loop LQR rollouts from random initial conditions, so
the student also sees the states it will actually meet.

Presets (section 4.6 of the brief; AI-4 checks their behaviour):
    v2  wide distribution, unbiased labels          -> the good model
    v3  same data, labels biased by +label_offset N  -> drifts, must fail shadow
    v4  small angles only, and the teacher is an LQR designed for a pole
        demo.v4_pole_factor times too long (sim-to-real gap): fine near
        upright, diverges after the demo kick that ctrl_safe survives

Usage: host/.venv/bin/python host/train/train_bc.py --preset v2 [--out build/models/v2.cnry]

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cartpole import REPO, CartPole, load_params, simulate  # noqa: E402
from lqr import design  # noqa: E402
from export_cnry import save  # noqa: E402
from mlp import MLP, train  # noqa: E402

PRESETS = {
    #       box half-widths [x, xd, th, thd]      label offset [N]   wrong teacher model
    "v2": dict(box=[1.5, 2.0, 0.40, 2.0], offset=0.0, rollouts=True, wrong_pole=False),
    "v3": dict(box=[1.5, 2.0, 0.40, 2.0], offset=7.0, rollouts=True, wrong_pole=False),
    "v4": dict(box=[0.5, 0.5, 0.10, 0.5], offset=0.0, rollouts=False, wrong_pole=True),
}


def wrong_pole_gain(params, factor: float):
    """LQR gain designed (same Q, R) for a pole `factor` times the real half_length."""
    p2 = {**params, "plant": {**params["plant"], "half_length": params["plant"]["half_length"] * factor}}
    return design(p2)[0]


def teacher(params, wrong_pole: bool = False):
    K = wrong_pole_gain(params, params["demo"]["v4_pole_factor"]) if wrong_pole else np.array(params["lqr"]["K"])
    u_max = params["plant"]["u_max"]
    return lambda X: np.clip(-(np.atleast_2d(X) @ K), -u_max, u_max)


def make_dataset(params, box, rollouts: bool, n_box: int, n_roll: int, rng):
    box = np.asarray(box)
    X = [rng.uniform(-box, box, size=(n_box, 4))]
    if rollouts:
        plant = CartPole.from_params(params)
        p = params["plant"]
        K = np.array(params["lqr"]["K"])
        for _ in range(n_roll):
            x0 = rng.uniform(-box, box)
            noisy = lambda x: -float(K @ x) + rng.normal(0.0, 1.0)  # noqa: E731
            Xr, _ = simulate(plant, x0, noisy, 150, p["control_dt"], p["substeps"], p["u_max"])
            keep = (np.abs(Xr[:, 0]) < p["x_limit"]) & (np.abs(Xr[:, 2]) < 0.6)
            X.append(Xr[keep])
    return np.concatenate(X)


def closed_loop_ok(params, model, x0, seconds=10.0):
    plant = CartPole.from_params(params)
    p = params["plant"]
    X, _ = simulate(plant, x0, model, int(seconds / p["control_dt"]), p["control_dt"], p["substeps"], p["u_max"])
    crashed = np.any(np.abs(X[:, 0]) > p["x_limit"]) or np.any(np.abs(X[:, 2]) > p["theta_limit"])
    return (not crashed) and abs(X[-1, 2]) < 0.02, X


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--preset", choices=sorted(PRESETS), default="v2")
    ap.add_argument("--out", type=Path)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--steps", type=int, default=15000)
    args = ap.parse_args()

    params = load_params()
    cfg = PRESETS[args.preset]
    rng = np.random.default_rng(args.seed)
    X = make_dataset(params, cfg["box"], cfg["rollouts"], 40000, 150, rng)
    U = teacher(params, cfg["wrong_pole"])(X) + cfg["offset"]
    u_max = params["plant"]["u_max"]
    U = np.clip(U, -u_max, u_max)
    print(f"preset {args.preset}: {len(X)} samples, label offset {cfg['offset']} N")

    model = MLP.init([4, 32, 32, 1], X.mean(axis=0), X.std(axis=0) + 1e-6, u_max, rng)
    rmse = train(model, X, U, steps=args.steps, batch=256, lr=3e-3, rng=rng, log_every=2000)
    model = model.as_float32()
    rmse32 = float(np.sqrt(np.mean((model.forward(X) - U) ** 2)))
    print(f"training RMSE vs labels: {rmse:.4f} N (float32 weights: {rmse32:.4f} N)")

    ok, Xc = closed_loop_ok(params, model, [0.0, 0.0, 0.3, 0.0])
    print(f"closed loop from theta0=0.3: settled={ok} max|theta|={np.max(np.abs(Xc[:, 2])):.3f} "
          f"final={np.array2string(Xc[-1], precision=4)}")

    out = args.out or (REPO / "build" / "models" / f"{args.preset}.cnry")
    out.parent.mkdir(parents=True, exist_ok=True)
    save(model, out)
    print(f"wrote {out.relative_to(REPO) if out.is_relative_to(REPO) else out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
