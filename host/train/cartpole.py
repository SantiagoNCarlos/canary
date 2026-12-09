"""Cart-pole dynamics, bit-for-bit the same equations as common/cartpole.c.

State x = [x, x_dot, theta, theta_dot], theta = 0 upright. Parameters come
from common/params.json (the single source of truth).

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
from __future__ import annotations

import json
import math
from dataclasses import dataclass
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]
PARAMS_JSON = REPO / "common" / "params.json"


def load_params(path: Path = PARAMS_JSON) -> dict:
    with open(path) as f:
        return json.load(f)


@dataclass(frozen=True)
class CartPole:
    cart_mass: float
    pole_mass: float
    half_length: float
    gravity: float

    @classmethod
    def from_params(cls, params: dict | None = None) -> "CartPole":
        p = (params or load_params())["plant"]
        return cls(p["cart_mass"], p["pole_mass"], p["half_length"], p["gravity"])

    def deriv(self, x, u: float) -> np.ndarray:
        total = self.cart_mass + self.pole_mass
        pml = self.pole_mass * self.half_length
        s = math.sin(x[2])
        c = math.cos(x[2])
        thd = x[3]
        temp = (u + pml * thd * thd * s) / total
        thacc = (self.gravity * s - c * temp) / (
            self.half_length * (4.0 / 3.0 - self.pole_mass * c * c / total)
        )
        xacc = temp - pml * thacc * c / total
        return np.array([x[1], xacc, thd, thacc])

    def rk4_step(self, x, u: float, h: float) -> np.ndarray:
        x = np.asarray(x, dtype=float)
        k1 = self.deriv(x, u)
        k2 = self.deriv(x + 0.5 * h * k1, u)
        k3 = self.deriv(x + 0.5 * h * k2, u)
        k4 = self.deriv(x + h * k3, u)
        return x + h / 6.0 * (k1 + 2.0 * k2 + 2.0 * k3 + k4)

    def step(self, x, u: float, dt: float, substeps: int) -> np.ndarray:
        h = dt / substeps
        for _ in range(substeps):
            x = self.rk4_step(x, u, h)
        return x

    def linearize(self, eps: float = 1e-6):
        """Continuous-time A, B around the upright equilibrium (central differences)."""
        x0 = np.zeros(4)
        A = np.zeros((4, 4))
        for i in range(4):
            d = np.zeros(4)
            d[i] = eps
            A[:, i] = (self.deriv(x0 + d, 0.0) - self.deriv(x0 - d, 0.0)) / (2 * eps)
        B = ((self.deriv(x0, eps) - self.deriv(x0, -eps)) / (2 * eps)).reshape(4, 1)
        return A, B


def simulate(plant: CartPole, x0, controller, steps: int, dt: float, substeps: int, u_max: float):
    """Closed-loop simulation. controller(x) -> u (saturated to u_max). Returns (X, U)."""
    xs = [np.asarray(x0, dtype=float)]
    us = []
    x = xs[0]
    for _ in range(steps):
        u = float(np.clip(controller(x), -u_max, u_max))
        x = plant.step(x, u, dt, substeps)
        xs.append(x)
        us.append(u)
    return np.array(xs), np.array(us)
