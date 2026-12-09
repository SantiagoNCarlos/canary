"""Vectorized cart-pole closed loop: N trajectories at once (numpy).

Same equations, RK4 integrator, substeps and saturation as cartpole.py and
common/cartpole.c, but over arrays of states (N, 4), so region-of-attraction
estimates and kick sweeps over hundreds of trajectories run in seconds.

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
from __future__ import annotations

import numpy as np


class BatchCartPole:
    def __init__(self, params: dict, half_length: float | None = None):
        p = params["plant"]
        self.mc, self.mp, self.g = p["cart_mass"], p["pole_mass"], p["gravity"]
        self.l = p["half_length"] if half_length is None else half_length
        self.dt, self.sub, self.u_max = p["control_dt"], p["substeps"], p["u_max"]
        self.x_limit, self.theta_limit = p["x_limit"], p["theta_limit"]

    def deriv(self, X, u):
        total = self.mc + self.mp
        pml = self.mp * self.l
        s, c = np.sin(X[:, 2]), np.cos(X[:, 2])
        thd = X[:, 3]
        temp = (u + pml * thd * thd * s) / total
        thacc = (self.g * s - c * temp) / (self.l * (4.0 / 3.0 - self.mp * c * c / total))
        xacc = temp - pml * thacc * c / total
        return np.stack([X[:, 1], xacc, thd, thacc], axis=1)

    def step(self, X, u):
        h = self.dt / self.sub
        for _ in range(self.sub):
            k1 = self.deriv(X, u)
            k2 = self.deriv(X + 0.5 * h * k1, u)
            k3 = self.deriv(X + 0.5 * h * k2, u)
            k4 = self.deriv(X + h * k3, u)
            X = X + h / 6.0 * (k1 + 2.0 * k2 + 2.0 * k3 + k4)
        return X

    def crashed(self, X):
        return (np.abs(X[:, 0]) > self.x_limit) | (np.abs(X[:, 2]) > self.theta_limit)


def linear(K):
    K = np.asarray(K, float)
    return lambda X: -(X @ K)


def mlp(model):
    return lambda X: model.forward(X)


def run(plant: BatchCartPole, X0, controller, steps: int, kick=None, P=None):
    """Closed loop for `steps` ticks. kick = (force, ticks) is added on top of the
    saturated command for the first `ticks` ticks (like plant_sim). Returns a dict
    with the final states, per-trajectory crash flag (latched), max |theta|, max |x|
    and, if P is given, max V(x) = x^T P x along the way."""
    X = np.array(X0, float)
    n = len(X)
    crashed = np.zeros(n, bool)
    max_th = np.abs(X[:, 2]).copy()
    max_x = np.abs(X[:, 0]).copy()
    max_v = np.einsum("ni,ij,nj->n", X, P, X) if P is not None else None
    for k in range(steps):
        u = np.clip(controller(X), -plant.u_max, plant.u_max)
        if kick is not None and k < kick[1]:
            u = u + kick[0]
        X = plant.step(X, u)
        crashed |= plant.crashed(X)
        # a crashed pole stays crashed (plant_sim freezes); stop it diverging to inf
        X = np.where(crashed[:, None], np.nan_to_num(X, nan=0.0, posinf=0.0, neginf=0.0), X)
        max_th = np.maximum(max_th, np.abs(X[:, 2]))
        max_x = np.maximum(max_x, np.abs(X[:, 0]))
        if P is not None:
            max_v = np.maximum(max_v, np.einsum("ni,ij,nj->n", X, P, X))
    return {"X": X, "crashed": crashed, "max_theta": max_th, "max_x": max_x, "max_v": max_v}


def settled(X, tol_theta=0.01, tol_x=0.05):
    return (np.abs(X[:, 2]) < tol_theta) & (np.abs(X[:, 0]) < tol_x)


def ellipsoid_surface(P, c, n, rng):
    """n states with x^T P x = c, random directions."""
    D = rng.normal(size=(n, P.shape[0]))
    v = np.einsum("ni,ij,nj->n", D, P, D)
    return D * np.sqrt(c / v)[:, None]
