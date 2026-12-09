#!/usr/bin/env python3
"""AI-4: calibrate the demo kick (section 4.6).

From the upright equilibrium, a force F is added on top of the saturated
command for demo.kick_ms (as plant_sim does for CANARY_MSG_PLANT_KICK), and the
nonlinear closed loop runs for 8 s. For every F we record, per controller,
whether it recovers (never crashes and ends near upright), whether it
diverges (the pole falls or the cart hits x_limit) and the peak |theta|:

    ctrl_safe   the LQR of params.json
    v2, v4      the .cnry models (float32 MLP, same math as ctrl_ai)
    canary      v4 under Canary's authority rule (section 4.5): v4 commands
                only while x is in the envelope E and its one-step prediction
                stays in E; otherwise ctrl_safe, back to v4 after T_recover
                ticks with V(x) < c_in (no rollback modelled)

The calibration range [F_lo, F_hi] is the widest interval where ctrl_safe
recovers for every F and v4 diverges for every F. The demo itself runs v4
until Canary takes authority away, and the twin cannot see the kick, so v4's
first ticks of the kick are applied; the demo range is therefore narrowed to
where the "canary" loop also never diverges. The demo kick is the middle of
that narrowed range, rounded to 0.5 N. Written to params.json:
demo.kick_N, demo.kick_range_N (ctrl_safe vs v4), demo.kick_range_canary_N.
Also writes the plot and a CSV to docs/evidence/.

Usage: host/.venv/bin/python host/train/kick_sweep.py [--no-write]

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from batch import BatchCartPole, linear, mlp, run, settled  # noqa: E402
from cartpole import PARAMS_JSON, REPO, load_params  # noqa: E402
from export_cnry import load  # noqa: E402

EVIDENCE = REPO / "docs" / "evidence"
STEPS = 800


def envelope_test(params):
    P = np.array(params["lqr"]["P"])
    env, c_max = params["envelope"], params["lqr"]["c_max"]

    def inside(X):
        V = np.einsum("ni,ij,nj->n", X, P, X)
        return (V <= c_max) & (np.abs(X[:, 2]) <= env["theta_max"]) & (np.abs(X[:, 0]) <= env["x_max"])

    return inside, P


def run_canary(plant, params, F, ticks, ai, safe):
    """v4 under the authority rule + one-step V4 check + recovery hysteresis."""
    inside, P = envelope_test(params)
    c_in, t_rec = params["lqr"]["c_in"], params["timing"]["t_recover_ticks"]
    n = len(F)
    X = np.zeros((n, 4))
    ai_mode = np.ones(n, bool)
    good = np.zeros(n, int)
    crashed = np.zeros(n, bool)
    max_th = np.zeros(n)
    ai_ticks = np.zeros(n, int)
    for k in range(STEPS):
        u_ai = np.clip(ai(X), -plant.u_max, plant.u_max)
        u_safe = np.clip(safe(X), -plant.u_max, plant.u_max)
        valid = inside(X) & inside(plant.step(X, u_ai))  # authority + V4 (b)
        ai_mode &= valid
        V = np.einsum("ni,ij,nj->n", X, P, X)
        good = np.where(~ai_mode & valid & (V < c_in), good + 1, 0)
        back = ~ai_mode & (good >= t_rec)
        ai_mode |= back
        u = np.where(ai_mode, u_ai, u_safe)
        ai_ticks += ai_mode
        if k < ticks:
            u = u + F
        X = plant.step(X, u)
        crashed |= plant.crashed(X)
        X = np.where(crashed[:, None], 0.0, X)
        max_th = np.maximum(max_th, np.abs(X[:, 2]))
    return {"X": X, "crashed": crashed, "max_theta": max_th, "ai_ticks": ai_ticks}


def widest_range(F, safe_ok, v4_ok):
    """Widest [F_lo, F_hi] with safe_ok and not v4_ok at every grid point."""
    good = safe_ok & ~v4_ok
    best, start = None, None
    for i, g in enumerate(list(good) + [False]):
        if g and start is None:
            start = i
        if not g and start is not None:
            if best is None or (i - 1 - start) > (best[1] - best[0]):
                best = (start, i - 1)
            start = None
    return None if best is None else (float(F[best[0]]), float(F[best[1]]))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--no-write", action="store_true")
    ap.add_argument("--fmax", type=float, default=40.0)
    ap.add_argument("--df", type=float, default=0.25)
    args = ap.parse_args()

    params = load_params()
    plant = BatchCartPole(params)
    ticks = int(round(params["demo"]["kick_ms"] / (1000 * plant.dt)))
    F = np.arange(0.0, args.fmax + 1e-9, args.df)
    X0 = np.zeros((len(F), 4))
    safe = linear(params["lqr"]["K"])
    models = {v: mlp(load(REPO / "build" / "models" / f"{v}.cnry")) for v in ("v2", "v4")}

    res = {"ctrl_safe": run(plant, X0, safe, STEPS, kick=(F, ticks))}
    for v, c in models.items():
        res[v] = run(plant, X0, c, STEPS, kick=(F, ticks))
    res["canary"] = run_canary(plant, params, F, ticks, models["v4"], safe)
    ok = {k: ~r["crashed"] & settled(r["X"], 0.02, 0.2) for k, r in res.items()}

    rng = widest_range(F, ok["ctrl_safe"], ~res["v4"]["crashed"])
    rng_c = widest_range(F, ok["ctrl_safe"] & ~res["canary"]["crashed"], ~res["v4"]["crashed"])
    if rng is None or rng_c is None:
        print("ERROR: no kick where ctrl_safe recovers and v4 diverges", file=sys.stderr)
        return 1
    f_lo, f_hi = rng
    kick = float(np.round((rng_c[0] + rng_c[1]) / 2 * 2) / 2)
    i = int(np.argmin(np.abs(F - kick)))
    for k in res:
        first_fail = F[~ok[k]][0] if (~ok[k]).any() else None
        first_crash = F[res[k]["crashed"]][0] if res[k]["crashed"].any() else None
        print(f"{k:9s}: recovers up to {first_fail - args.df if first_fail is not None else F[-1]:.2f} N, "
              f"diverges from {first_crash if first_crash is not None else '-'} N;"
              f"  at the demo kick: {'recovers' if ok[k][i] else ('DIVERGES' if res[k]['crashed'][i] else 'does not settle')}"
              f" (peak |theta| {res[k]['max_theta'][i]:.3f} rad)")
    print(f"range where ctrl_safe recovers and v4 diverges: [{f_lo:.2f}, {f_hi:.2f}] N for {params['demo']['kick_ms']} ms")
    print(f"  ... and the canary loop (v4 until the switch) also survives: [{rng_c[0]:.2f}, {rng_c[1]:.2f}] N"
          f" -> demo kick {kick:.1f} N")

    # the other sign at the demo kick (the MLP is not exactly symmetric)
    neg = {k: run(plant, np.zeros((1, 4)), c, STEPS, kick=(np.array([-kick]), ticks))
           for k, c in (("ctrl_safe", safe), ("v4", models["v4"]))}
    for k, r in neg.items():
        print(f"  -{kick:.1f} N: {k} {'recovers' if (~r['crashed'] & settled(r['X'], 0.02, 0.2))[0] else ('DIVERGES' if r['crashed'][0] else 'does not settle')}")

    EVIDENCE.mkdir(parents=True, exist_ok=True)
    csv = EVIDENCE / "2026-11-23_kick_sweep.csv"
    with open(csv, "w") as f:
        f.write("force_N," + ",".join(f"{k}_recovers,{k}_diverges,{k}_peak_theta" for k in res) + "\n")
        for j, fj in enumerate(F):
            f.write(f"{fj:.2f}," + ",".join(f"{int(ok[k][j])},{int(res[k]['crashed'][j])},{res[k]['max_theta'][j]:.4f}"
                                             for k in res) + "\n")
    plot(F, res, ok, params, rng, rng_c, kick, EVIDENCE / "2026-11-23_kick_sweep.png")
    print(f"wrote {csv.relative_to(REPO)} and the plot")

    if not args.no_write:
        params["demo"]["kick_range_N"] = [f_lo, f_hi]
        params["demo"]["kick_range_canary_N"] = list(rng_c)
        params["demo"]["kick_N"] = kick
        with open(PARAMS_JSON, "w") as f:
            json.dump(params, f, indent=2)
            f.write("\n")
        print("wrote demo.kick_N and demo.kick_range_N to common/params.json")
    return 0


def plot(F, res, ok, params, rng, rng_c, kick, out):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    lim = params["plant"]["theta_limit"]
    fig, ax = plt.subplots(figsize=(8, 4.5), dpi=130)
    ax.axvspan(rng[0], rng[1], color="#eef3ee", label=f"ctrl_safe recovers, v4 diverges [{rng[0]:.2f}, {rng[1]:.2f}] N")
    ax.axvspan(rng_c[0], rng_c[1], color="#d3e6d3", label=f"... and Canary with v4 survives [{rng_c[0]:.2f}, {rng_c[1]:.2f}] N")
    styles = {"ctrl_safe": ("#1f4e9c", "-", "ctrl_safe (LQR)"), "v2": ("#6b8e23", "--", "v2"),
              "v4": ("#c0392b", "-", "v4 (LQR clone, wrong pole length)"),
              "canary": ("#7d3c98", ":", "v4 under Canary's authority rule")}
    for k, (c, ls, lab) in styles.items():
        ax.plot(F, np.minimum(res[k]["max_theta"], lim), color=c, ls=ls, lw=1.6, label=lab)
        fail = res[k]["crashed"]
        if fail.any():
            ax.plot(F[fail], np.full(fail.sum(), lim), "x", color=c, ms=3)
    ax.axhline(params["envelope"]["theta_max"], color="#888", lw=0.8, ls="--")
    ax.text(0.3, params["envelope"]["theta_max"] + 0.02, "theta_max (envelope)", color="#666", fontsize=8)
    ax.axhline(lim, color="#444", lw=0.8)
    ax.text(0.3, lim - 0.07, "theta_limit / x_limit: diverged (x marks)", color="#444", fontsize=8)
    ax.axvline(kick, color="#333", lw=1.0, ls="-.")
    ax.text(kick + 0.3, 0.1, f"demo kick {kick:.1f} N", fontsize=8)
    ax.set_xlabel(f"kick force [N] for {params['demo']['kick_ms']} ms, from upright")
    ax.set_ylabel("peak |theta| [rad]")
    ax.set_title("Demo kick calibration: ctrl_safe recovers, v4 diverges")
    ax.set_ylim(0, lim + 0.05)
    ax.legend(fontsize=8, loc="center right")
    fig.tight_layout()
    fig.savefig(out)


if __name__ == "__main__":
    sys.exit(main())
