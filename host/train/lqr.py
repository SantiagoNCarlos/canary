#!/usr/bin/env python3
"""CTL-1: design the safe LQR controller and export K and P to params.json.

The cart-pole is linearized around the upright equilibrium, discretized with a
zero-order hold at the control period (10 ms) and the discrete algebraic
Riccati equation is solved with the Q and R stored in params.json:

    u_k = -K x_k,   V(x) = x^T P x   (P is reused by the supervisor's V4 check)

Usage:
    host/.venv/bin/python host/train/lqr.py            # design, check, export
    host/.venv/bin/python host/train/lqr.py --no-write # design and check only

Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import numpy as np
from scipy.linalg import expm, solve_discrete_are

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cartpole import PARAMS_JSON, CartPole, load_params, simulate  # noqa: E402


def discretize(A, B, dt):
    """Exact zero-order-hold discretization via the augmented matrix exponential."""
    n, m = A.shape[0], B.shape[1]
    M = np.zeros((n + m, n + m))
    M[:n, :n] = A
    M[:n, n:] = B
    Md = expm(M * dt)
    return Md[:n, :n], Md[:n, n:]


def design(params: dict):
    plant = CartPole.from_params(params)
    dt = params["plant"]["control_dt"]
    Q = np.diag(params["lqr"]["Q"])
    R = np.array([[params["lqr"]["R"]]])
    A, B = plant.linearize()
    Ad, Bd = discretize(A, B, dt)
    P = solve_discrete_are(Ad, Bd, Q, R)
    K = np.linalg.solve(R + Bd.T @ P @ Bd, Bd.T @ P @ Ad)
    eig = np.linalg.eigvals(Ad - Bd @ K)
    return K.ravel(), P, eig


def envelope_levels(params: dict, P):
    """c_max: the largest level set {x^T P x <= c} that fits inside |theta| <= theta_max
    and |x| <= x_max (for an ellipsoid, max of e_i^T x is sqrt(c * (P^-1)_ii)).
    c_in = c_in_ratio * c_max gives the recovery hysteresis of section 4.5."""
    env = params["envelope"]
    Pinv = np.linalg.inv(P)
    c_theta = env["theta_max"] ** 2 / Pinv[2, 2]
    c_x = env["x_max"] ** 2 / Pinv[0, 0]
    c_max = float(min(c_theta, c_x))
    return c_max, float(env["c_in_ratio"] * c_max)


def lqr_controller(K):
    K = np.asarray(K, dtype=float)
    return lambda x: -float(K @ x)


def settles(params: dict, K, x0, seconds: float = 10.0, tol_theta: float = 0.01, tol_x: float = 0.05):
    """Nonlinear closed loop with saturation; True if it ends near upright and never crashes."""
    plant = CartPole.from_params(params)
    p = params["plant"]
    steps = int(round(seconds / p["control_dt"]))
    X, U = simulate(plant, x0, lqr_controller(K), steps, p["control_dt"], p["substeps"], p["u_max"])
    crashed = bool(np.any(np.abs(X[:, 0]) > p["x_limit"]) or np.any(np.abs(X[:, 2]) > p["theta_limit"]))
    final = X[-1]
    ok = (not crashed) and abs(final[2]) < tol_theta and abs(final[0]) < tol_x
    return ok, X, U


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--no-write", action="store_true", help="do not update params.json")
    args = ap.parse_args()

    params = load_params()
    K, P, eig = design(params)
    print("K =", np.array2string(K, precision=6))
    print("closed-loop |eig| =", np.array2string(np.abs(eig), precision=4))
    if np.any(np.abs(eig) >= 1.0):
        print("ERROR: closed loop is not stable", file=sys.stderr)
        return 1

    ok, X, U = settles(params, K, [0.0, 0.0, 0.3, 0.0])
    print(f"theta0=0.3 rad: settled={ok} max|x|={np.max(np.abs(X[:, 0])):.3f} m "
          f"max|u|={np.max(np.abs(U)):.2f} N final={np.array2string(X[-1], precision=4)}")
    if not ok:
        print("ERROR: LQR does not stabilize from theta0 = 0.3 rad", file=sys.stderr)
        return 1

    c_max, c_in = envelope_levels(params, P)
    print(f"envelope: c_max={c_max:.3f} c_in={c_in:.3f}  V(theta=0.3)={P[2, 2] * 0.09:.3f}")

    if not args.no_write:
        params["lqr"]["c_max"] = c_max
        params["lqr"]["c_in"] = c_in
        params["lqr"]["K"] = [float(k) for k in K]
        params["lqr"]["P"] = [[float(v) for v in row] for row in P]
        with open(PARAMS_JSON, "w") as f:
            json.dump(params, f, indent=2)
            f.write("\n")
        print(f"wrote K and P to {PARAMS_JSON.relative_to(PARAMS_JSON.parents[1])}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
