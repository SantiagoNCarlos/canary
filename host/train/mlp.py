"""Tiny MLP (numpy only) used for Canary's AI controllers.

Architecture (stored in the .cnry format, see export_cnry.py): input normalization with a stored
mean/std, hidden layers with tanh, and a tanh output scaled to +/- out_scale
(u_max). The C inference in common/cnry.c computes exactly the same thing in
float32.

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
from __future__ import annotations

from dataclasses import dataclass, field

import numpy as np

ACT_TANH = 1  # activation codes stored in the .cnry file
ACT_LINEAR = 0


@dataclass
class MLP:
    dims: list[int]
    in_mean: np.ndarray
    in_std: np.ndarray
    out_scale: float
    W: list[np.ndarray] = field(default_factory=list)  # W[i] has shape (dims[i+1], dims[i])
    b: list[np.ndarray] = field(default_factory=list)
    acts: list[int] = field(default_factory=list)

    @classmethod
    def init(cls, dims, in_mean, in_std, out_scale, rng: np.random.Generator) -> "MLP":
        W, b = [], []
        for i in range(len(dims) - 1):
            lim = np.sqrt(6.0 / (dims[i] + dims[i + 1]))  # Glorot uniform
            W.append(rng.uniform(-lim, lim, size=(dims[i + 1], dims[i])))
            b.append(np.zeros(dims[i + 1]))
        acts = [ACT_TANH] * (len(dims) - 1)  # output also tanh, then scaled
        return cls(list(dims), np.asarray(in_mean, float), np.asarray(in_std, float), float(out_scale), W, b, acts)

    def forward(self, X: np.ndarray, keep: bool = False):
        """X: (n, dims[0]). Returns u (n,) and, if keep, the activations for backprop."""
        h = (np.atleast_2d(X) - self.in_mean) / self.in_std
        cache = [h]
        for Wi, bi, a in zip(self.W, self.b, self.acts):
            z = h @ Wi.T + bi
            h = np.tanh(z) if a == ACT_TANH else z
            cache.append(h)
        u = self.out_scale * h[:, 0]
        return (u, cache) if keep else u

    def __call__(self, x) -> float:
        return float(self.forward(np.asarray(x, float)[None, :])[0])

    def as_float32(self) -> "MLP":
        f = lambda a: np.asarray(a, np.float32).astype(np.float64)  # noqa: E731
        return MLP(self.dims, f(self.in_mean), f(self.in_std), float(np.float32(self.out_scale)),
                   [f(w) for w in self.W], [f(v) for v in self.b], list(self.acts))


def train(model: MLP, X: np.ndarray, U: np.ndarray, steps: int, batch: int, lr: float,
          rng: np.random.Generator, log_every: int = 0) -> float:
    """Minimize mean((u_hat - u)^2 / out_scale^2) with Adam. Returns the final full-set RMSE [N]."""
    params = model.W + model.b
    m = [np.zeros_like(p) for p in params]
    v = [np.zeros_like(p) for p in params]
    b1, b2, eps = 0.9, 0.999, 1e-8
    nl = len(model.W)
    for t in range(1, steps + 1):
        idx = rng.integers(0, len(X), size=batch)
        u_hat, cache = model.forward(X[idx], keep=True)
        # d loss / d (output pre-scale activation)
        g = (2.0 / batch) * ((u_hat - U[idx]) / model.out_scale ** 2)[:, None] * model.out_scale
        gW, gb = [None] * nl, [None] * nl
        for i in reversed(range(nl)):
            h_out, h_in = cache[i + 1], cache[i]
            if model.acts[i] == ACT_TANH:
                g = g * (1.0 - h_out ** 2)
            gW[i] = g.T @ h_in
            gb[i] = g.sum(axis=0)
            g = g @ model.W[i]
        grads = gW + gb
        lr_t = lr * np.sqrt(1 - b2 ** t) / (1 - b1 ** t)
        for p, gr, mi, vi in zip(params, grads, m, v):
            mi *= b1
            mi += (1 - b1) * gr
            vi *= b2
            vi += (1 - b2) * gr * gr
            p -= lr_t * mi / (np.sqrt(vi) + eps)
        if log_every and t % log_every == 0:
            rmse = float(np.sqrt(np.mean((model.forward(X) - U) ** 2)))
            print(f"  step {t:5d} rmse {rmse:.4f} N")
    return float(np.sqrt(np.mean((model.forward(X) - U) ** 2)))
