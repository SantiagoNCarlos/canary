#!/usr/bin/env python3
"""The README's and RESULTS.md's charts, drawn only from data in docs/evidence/.

    host/.venv/bin/python host/docs_figures.py          # writes docs/media/fig_*.png

Colors are the dashboard's: Current AI teal, New AI violet, Backup controller orange; red only
for a fall. Every chart is labeled directly (no legend box) and its title is its takeaway.
"""
import json
import math
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
EV = ROOT / "docs" / "evidence"
OUT = ROOT / "docs" / "media"

CUR, NEW, BAK, BAD, INK, MUTE, LINE = "#0d9488", "#7c3aed", "#ea580c", "#dc2626", "#1b2330", "#6b7280", "#e5e7eb"
MODE_COLOR = {0: CUR, 1: BAK, 2: NEW, 3: MUTE}   # supervisor mode -> who drives (as in the dashboard)

plt.rcParams.update({
    "font.family": "DejaVu Sans", "font.size": 11, "axes.edgecolor": "#9ca3af", "axes.labelcolor": INK,
    "xtick.color": MUTE, "ytick.color": MUTE, "axes.spines.top": False, "axes.spines.right": False,
    "axes.grid": True, "grid.color": LINE, "grid.linewidth": 0.8, "figure.facecolor": "white",
    "axes.facecolor": "white", "savefig.facecolor": "white", "axes.titlesize": 13, "axes.titleweight": "bold",
    "axes.titlelocation": "left",
})


def states(log):
    """The CNRY3 telemetry samples of a recording, as dicts of floats (strings kept as they are)."""
    out = []
    for ln in open(log):
        if not ln.startswith("CNRY3 "):
            continue
        d = {}
        for kv in ln.split()[1:]:
            k, _, v = kv.partition("=")
            try:
                d[k] = float(v)
            except ValueError:
                d[k] = v
        out.append(d)
    return out


def since_push(ss):
    """(seconds since the push started, sample) for each sample; the push is the first u_kick != 0."""
    t0 = next(s["t_ns"] for s in ss if abs(s["u_kick"]) > 0)
    return [((s["t_ns"] - t0) / 1e9, s) for s in ss]


def with_without():
    yes = since_push(states(EV / "2026-12-13_demo_kvm.log"))
    no = since_push(states(EV / "2026-12-02_nocanary_demo.log"))
    lo, hi = -0.5, 4.0
    fig, (ax, band) = plt.subplots(2, 1, figsize=(9.5, 4.6), height_ratios=[6, 1], sharex=True,
                                   gridspec_kw={"hspace": 0.08})
    # without Canary: until it falls (the plant stops the pole at its limit)
    pts = [(t, math.degrees(s["th"])) for t, s in no if lo <= t <= hi]
    fall = next((t for t, a in pts if abs(a) >= 89.9), None)
    pts = [(t, a) for t, a in pts if fall is None or t <= fall]
    ax.plot([t for t, _ in pts], [a for _, a in pts], color=BAD, lw=2.2, ls="--")
    if fall is not None:
        ax.plot([fall], [pts[-1][1]], marker="X", ms=11, color=BAD)
        ax.annotate(f"Without Canary: v4 drops it, {fall:.2f} s after the push", (fall, pts[-1][1]),
                    xytext=(10, -4), textcoords="offset points", color=BAD, fontweight="bold", va="top")
    # with Canary
    pts = [(t, math.degrees(s["th"])) for t, s in yes if lo <= t <= hi]
    ax.plot([t for t, _ in pts], [a for _, a in pts], color=INK, lw=2.4)
    t_pk, peak = max(pts, key=lambda p: abs(p[1]))
    ax.annotate(f"With Canary: at most {abs(peak):.0f}°, then back upright", (t_pk, peak), xytext=(0.75, -19),
                textcoords="data", va="center", color=INK, fontweight="bold",
                arrowprops=dict(arrowstyle="-", color=INK, lw=0.8))
    ax.axvspan(0, 0.1, color=INK, alpha=0.10, lw=0)
    ax.text(0.05, 94, "16 N push", ha="center", va="bottom", color=INK, fontsize=10)
    ax.set_ylim(-25, 100)
    ax.set_ylabel("pole angle (°)")
    ax.axhline(0, color="#9ca3af", lw=0.9)
    ax.set_title("Same model, same push: without Canary the pendulum falls, with Canary it never does")
    # who drives, with Canary: one colored run per supervisor mode
    runs, cur = [], None
    for t, s in yes:
        if not lo <= t <= hi:
            continue
        m = int(s["mode"])
        if cur and cur[2] == m:
            cur[1] = t
        else:
            cur = [t, t, m]
            runs.append(cur)
    names = {0: "Current AI (v2)", 1: "Backup controller", 2: "New AI (v4)"}
    for a, b, m in runs:
        band.axvspan(a, b, color=MODE_COLOR.get(m, MUTE), lw=0)
        if b - a > 0.5:
            band.text((a + b) / 2, 0.5, names.get(m, ""), ha="center", va="center", color="white",
                      fontsize=10, fontweight="bold")
    band.set_yticks([])
    band.grid(False)
    band.set_ylabel("with Canary,\nwho drives", rotation=0, ha="right", va="center", fontsize=9, color=MUTE)
    for sp in ("left", "bottom"):
        band.spines[sp].set_visible(False)
    band.set_xlim(lo, hi)
    band.set_xlabel("seconds since the push")
    fig.savefig(OUT / "fig_with_without.png", dpi=150, bbox_inches="tight")
    plt.close(fig)


def push_sweep():
    rows = [ln.strip().split(",") for ln in open(EV / "2026-11-23_kick_sweep.csv")]
    head, rows = rows[0], [[float(v) for v in r] for r in rows[1:] if r and r[0]]
    col = {k: i for i, k in enumerate(head)}
    F = [r[0] for r in rows]

    def series(name):
        return [math.degrees(r[col[f"{name}_peak_theta"]]) for r in rows]

    fig, ax = plt.subplots(figsize=(9.5, 4.4))
    ax.axvspan(10.75, 21.0, color=CUR, alpha=0.10, lw=0)
    ax.text(15.9, 62, "Canary saves the pendulum\nthat v4 alone drops", ha="center", color=CUR, fontweight="bold")
    lines = [("ctrl_safe", BAK, "-", "Backup controller"), ("v2", CUR, ":", "Current AI (v2)"),
             ("v4", NEW, "--", "v4 alone"), ("canary", INK, "-", "v4 under Canary")]
    for key, c, ls, label in lines:
        th = [min(a, 97.0) for a in series(key)]
        fail = next((i for i, r in enumerate(rows) if r[col[f"{key}_diverges"]] > 0.5), len(rows))
        lw = 2.2 if key != "v2" else 2.6
        # solid while it survives, faded after its first failing push, an X at that push
        ax.plot(F[:fail], th[:fail], color=c, ls=ls, lw=lw)
        if fail < len(rows):
            ax.plot(F[fail - 1:], th[fail - 1:], color=c, ls=ls, lw=lw, alpha=0.22)
            ax.plot([F[fail]], [th[fail]], marker="X", ms=10, color=c, mec="white", mew=0.8, zorder=5)
    ax.annotate("v4 alone falls from 10.75 N", (10.75, 88), xytext=(-8, 0), textcoords="offset points",
                ha="right", color=NEW, fontweight="bold")
    ax.text(16.6, 40, "v4 under Canary:\nup to 21 N", color=INK, fontweight="bold")
    ax.annotate("Backup controller and v2: up to 24.25 N", (24.6, 20), xytext=(8, 0), textcoords="offset points",
                color=BAK, fontweight="bold")
    ax.axvline(16.0, color=INK, lw=1, ls="-.")
    ax.text(16.25, 4, "demo push 16 N", color=INK, fontsize=10)
    ax.axhline(90, color="#9ca3af", lw=0.9)
    ax.text(39.8, 91.5, "fallen", ha="right", color=MUTE, fontsize=9)
    ax.text(39.8, 72, "✕ first push it fails:\npole falls or cart hits the\nend of the track (±2.4 m)",
            ha="right", va="top", color=MUTE, fontsize=9)
    ax.set_xlim(0, 40)
    ax.set_ylim(0, 100)
    ax.set_xlabel("push force for 100 ms, from upright (N)")
    ax.set_ylabel("peak pole angle (°)")
    ax.set_title("How hard a push each controller survives (simulation)")
    fig.savefig(OUT / "fig_push_sweep.png", dpi=150, bbox_inches="tight")
    plt.close(fig)


def recheck():
    tr = json.load(open(EV / "2026-12-13_demo_kvm.twin.json"))["traces"][0]
    dt = tr["dt"]
    fig, ax = plt.subplots(figsize=(9.5, 4.0))
    for key, c, ls, label in (("ai", NEW, "--", f"New AI ({tr['ver']})"), ("lqr", BAK, "-", "Backup controller")):
        th = [math.degrees(v) for v in tr[key]["theta"]]
        t = [dt * (i + 1) for i in range(len(th))]
        ax.plot(t, th, color=c, ls=ls, lw=2.4)
        if key == "ai":
            ax.annotate(f"{label}: {th[-1]:.0f}° and falling", (t[-1], th[-1]), xytext=(-12, 0),
                        textcoords="offset points", ha="right", va="center", color=c, fontweight="bold")
        else:
            ax.text(0.98 * t[-1], -11, f"{label}: {th[-1]:.0f}° and recovering", ha="right", color=c,
                    fontweight="bold")
    ax.axhline(0, color="#9ca3af", lw=0.9)
    ax.set_xlim(0, dt * tr["steps"])
    ax.set_xlabel("seconds in the digital twin, from the state where the pendulum left the safe region")
    ax.set_ylabel("pole angle (°)")
    ax.set_title("The re-check: from the same state, only the Backup controller recovers")
    fig.savefig(OUT / "fig_recheck.png", dpi=150, bbox_inches="tight")
    plt.close(fig)


if __name__ == "__main__":
    with_without()
    push_sweep()
    recheck()
    print("wrote", ", ".join(str(p.relative_to(ROOT)) for p in sorted(OUT.glob("fig_*.png"))))
