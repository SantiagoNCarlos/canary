#!/usr/bin/env python3
"""CTL-1: design the safe LQR controller and export K and P to params.json.

The cart-pole is linearized around the upright equilibrium, discretized with a
zero-order hold at the control period (10 ms) and the discrete algebraic
Riccati equation is solved with the Q and R stored in params.json:

    u_k = -K x_k,   V(x) = x^T P x   (P is reused by the supervisor's V4 check)

Usage:
    host/.venv/bin/python host/train/lqr.py            # design, check, export
    host/.venv/bin/python host/train/lqr.py --no-write # design and check only

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import numpy as np
from scipy.linalg import expm, solve_discrete_are

sys.path.insert(0, str(Path(__file__).resolve().parent))
from batch import BatchCartPole, ellipsoid_surface, linear, run, settled  # noqa: E402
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


def box_level(params: dict, P) -> float:
    """Largest level set {x^T P x <= c} that fits inside |theta| <= theta_max and
    |x| <= x_max (for an ellipsoid, max of e_i^T x is sqrt(c * (P^-1)_ii))."""
    env = params["envelope"]
    Pinv = np.linalg.inv(P)
    return float(min(env["theta_max"] ** 2 / Pinv[2, 2], env["x_max"] ** 2 / Pinv[0, 0]))


def level_recovers(params: dict, K, P, c: float, n: int, seconds: float, seed: int) -> bool:
    """True if the saturated LQR, in the nonlinear sim, brings every one of n states
    sampled on {V = c} back to upright without leaving {V <= c} or crashing."""
    plant = BatchCartPole(params)
    X0 = ellipsoid_surface(P, c, n, np.random.default_rng(seed))
    r = run(plant, X0, linear(K), int(round(seconds / plant.dt)), P=P)
    ok = ~r["crashed"] & settled(r["X"]) & (r["max_v"] <= c * (1.0 + 1e-9))
    return bool(ok.all())


def roa_level(params: dict, K, P, n: int = 600, seconds: float = 5.0, seed: int = 7,
              lo: float = 1.0, hi: float = 5000.0, iters: int = 14) -> float:
    """c_roa: empirical region of attraction of ctrl_safe (section 4.5), as the
    largest invariant level set of V from which the LQR recovers, by bisection
    on c (deterministic: fixed seed and sample count)."""
    if not level_recovers(params, K, P, lo, n, seconds, seed):
        raise RuntimeError("LQR does not recover even from the smallest level")
    while level_recovers(params, K, P, hi, n, seconds, seed):
        lo, hi = hi, hi * 2.0
    for _ in range(iters):
        mid = 0.5 * (lo + hi)
        if level_recovers(params, K, P, mid, n, seconds, seed):
            lo = mid
        else:
            hi = mid
    return float(lo)


def envelope_levels(params: dict, P, K=None):
    """Envelope levels of section 4.5.

    c_roa  empirical region of attraction of the LQR (recoverable set R)
    c_max  = roa_margin * c_roa: the V bound of the envelope E (E also has the
           |theta| <= theta_max, |x| <= x_max box)
    c_box  largest level set inside that box
    c_in   = c_in_ratio * min(c_max, c_box): the AI only gets control back once
           the state is well inside the box (recovery hysteresis)
    """
    env = params["envelope"]
    K = np.asarray(params["lqr"]["K"] if K is None else K, float)
    c_roa = roa_level(params, K, P)
    c_max = float(env["roa_margin"] * c_roa)
    c_box = box_level(params, P)
    c_in = float(env["c_in_ratio"] * min(c_max, c_box))
    return {"c_roa": c_roa, "c_max": c_max, "c_box": c_box, "c_in": c_in}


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

    lv = envelope_levels(params, P, K)
    print("envelope: " + " ".join(f"{k}={v:.3f}" for k, v in lv.items()) + f"  V(theta=0.3)={P[2, 2] * 0.09:.3f}")

    if not args.no_write:
        params["lqr"].update(lv)
        params["lqr"]["K"] = [float(k) for k in K]
        params["lqr"]["P"] = [[float(v) for v in row] for row in P]
        with open(PARAMS_JSON, "w") as f:
            json.dump(params, f, indent=2)
            f.write("\n")
        print(f"wrote K and P to {PARAMS_JSON.relative_to(PARAMS_JSON.parents[1])}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
