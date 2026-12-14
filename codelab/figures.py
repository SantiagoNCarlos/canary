#!/usr/bin/env python3
"""Draw the codelab's figures into codelab/img/.

The figures are diagrams of what each step builds or shows. Every number in
them is one the codelab's text states (priorities, CPUs, the 100 ms period,
the 20 ms deadline, the 2899.8 ms call of step 7). The colors are Canary's:
teal for the supervisor, violet for the untrusted worker, orange for the safe
command, gray for the CPU load.

Usage: host/.venv/bin/python codelab/figures.py

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
import pathlib

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import FancyArrowPatch, FancyBboxPatch

OUT = pathlib.Path(__file__).resolve().parent / "img"
INK, MUTE, GRID = "#1b2330", "#5b6472", "#d1d5db"
SUP, WRK, SAFE, LOAD, BAD = "#0d9488", "#7c3aed", "#ea580c", "#6b7280", "#dc2626"
TINT = {SUP: "#e6f6f4", WRK: "#f3eefe", SAFE: "#fdeee4", LOAD: "#eef0f2", BAD: "#fdecec"}

plt.rcParams.update({
    "font.family": "DejaVu Sans",
    "font.size": 13,
    "text.color": INK,
    "axes.edgecolor": GRID,
    "axes.labelcolor": MUTE,
    "xtick.color": MUTE,
    "ytick.color": MUTE,
    "savefig.facecolor": "white",
})


def box(ax, x, y, w, h, color, title, lines=(), dashed=False, title_size=15):
    ax.add_patch(FancyBboxPatch((x, y), w, h, boxstyle="round,pad=0,rounding_size=0.12",
                                fc=TINT[color], ec=color, lw=2.2, ls=(0, (5, 3)) if dashed else "-"))
    ax.text(x + w / 2, y + h - 0.32, title, ha="center", va="top", fontsize=title_size, fontweight="bold", color=INK)
    for i, ln in enumerate(lines):
        ax.text(x + w / 2, y + h - 0.85 - 0.44 * i, ln, ha="center", va="top", fontsize=13, color=MUTE)


def arrow(ax, a, b, color=INK, style="-|>", ls="-", rad=0.0, lw=1.8):
    ax.add_patch(FancyArrowPatch(a, b, arrowstyle=style, mutation_scale=18, color=color, lw=lw, ls=ls,
                                 connectionstyle=f"arc3,rad={rad}", shrinkA=2, shrinkB=2))


def canvas(w, h, xmax, ymax):
    fig, ax = plt.subplots(figsize=(w, h))
    ax.set_xlim(0, xmax)
    ax.set_ylim(0, ymax)
    ax.axis("off")
    return fig, ax


def save(fig, name):
    OUT.mkdir(exist_ok=True)
    fig.savefig(OUT / name, dpi=150, bbox_inches="tight", pad_inches=0.15)
    plt.close(fig)
    print(f"wrote codelab/img/{name}")


def hero():
    """What you'll build: the three programs, and what the supervisor guarantees."""
    fig, ax = canvas(10, 5.0, 10, 5.0)
    box(ax, 0.2, 2.4, 3.0, 2.4, SUP, "supervisor", ["priority 18 · CPU 0", "needs a command", "every 100 ms"])
    box(ax, 6.3, 2.4, 3.5, 2.4, WRK, "worker  (untrusted)", ["priority 10 · CPU 1", "answers with a command…", "…or hangs"],
        dashed=True)
    arrow(ax, (3.25, 4.05), (6.25, 4.05))
    ax.text(4.75, 4.2, "request, 20 ms deadline", ha="center", va="bottom", fontsize=12)
    arrow(ax, (6.25, 3.05), (3.25, 3.05))
    ax.text(4.75, 2.9, "command", ha="center", va="top", fontsize=12)
    ax.text(8.05, 2.15, "busy: a CPU load on CPU 1,\nat the priority you choose", ha="center", va="top", fontsize=13,
            color=LOAD)
    # the guarantee, as a strip of 100 ms periods (a sketch of step 5's output)
    y, h, n = 0.35, 0.62, 20
    kind = ["w"] * 6 + ["s"] * 8 + ["w"] * 6
    for i, k in enumerate(kind):
        c = WRK if k == "w" else SAFE
        ax.add_patch(FancyBboxPatch((0.2 + i * 0.48, y), 0.42, h, boxstyle="round,pad=0,rounding_size=0.06",
                                    fc=c, ec="none", alpha=0.9 if k == "s" else 0.55))
    ax.text(0.2 + 2.75 * 0.48, y + h + 0.12, "worker answers", ha="center", va="bottom", fontsize=12, color=WRK,
            fontweight="bold")
    ax.text(0.2 + 9.75 * 0.48, y + h + 0.12, "hang: SAFE in the same period", ha="center", va="bottom",
            fontsize=12, color=SAFE, fontweight="bold")
    ax.text(0.2 + 16.75 * 0.48, y + h + 0.12, "worker is back", ha="center", va="bottom", fontsize=12, color=WRK,
            fontweight="bold")
    ax.text(0.2, 0.08, "each square is one 100 ms period: a command in every one of them (sketch)", fontsize=12.5,
            color=MUTE, va="bottom")
    save(fig, "hero.png")


def ladder(ax, x0, title, worker_prio, busy_note, busy_ok):
    """One CPU 1 priority ladder for the priority-inheritance figure."""
    ax.text(x0 + 2.0, 9.55, title, ha="center", va="bottom", fontsize=13.5, fontweight="bold", family="DejaVu Sans")
    ax.plot([x0 + 0.6, x0 + 0.6], [0.8, 9.2], color=GRID, lw=2)
    for p in (10, 15, 18):
        yy = 0.8 + (p - 8) * 0.8
        ax.plot([x0 + 0.5, x0 + 0.7], [yy, yy], color=MUTE, lw=1.5)
        ax.text(x0 + 0.35, yy, str(p), ha="right", va="center", fontsize=12, color=MUTE)
    def pill(p, color, label):
        yy = 0.8 + (p - 8) * 0.8
        ax.add_patch(FancyBboxPatch((x0 + 0.95, yy - 0.42), 3.1, 0.84, boxstyle="round,pad=0,rounding_size=0.3",
                                    fc=TINT[color], ec=color, lw=2))
        ax.text(x0 + 2.5, yy, label, ha="center", va="center", fontsize=12.5, color=INK)
    pill(worker_prio, WRK, f"hung worker at {worker_prio}")
    pill(15, LOAD, "busy at 15")
    ax.text(x0 + 2.4, 0.05, busy_note, ha="center", va="bottom", fontsize=13, fontweight="bold",
            color=INK if busy_ok else BAD)


def priority_trap():
    fig, ax = canvas(10, 4.9, 10, 10.4)
    ladder(ax, 0.2, "default channel", 18, "busy gets 0 % of CPU 1", False)
    ladder(ax, 5.6, "_NTO_CHF_FIXED_PRIORITY", 10, "busy gets about 100 %", True)
    ax.text(0.2 + 2.5, 0.8 + 8.5 * 0.8, "it took the supervisor's 18\nwith the request", ha="center",
            va="center", fontsize=12.5, color=WRK)
    ax.text(5.0, 10.25, "CPU 1, while the worker hangs on a request", ha="center", va="bottom", fontsize=13,
            color=MUTE)
    save(fig, "priority-trap.png")


def deadline_stall():
    fig, ax = plt.subplots(figsize=(10, 3.9))
    lanes = {"supervisor\n(CPU 0, 18)": 2.0, "busy\n(CPU 1, 15)": 1.0, "worker\n(CPU 1, 10)": 0.0}
    end = 2.8998
    ax.barh(2.0, end, left=0, height=0.5, color=TINT[SUP], edgecolor=SUP, lw=2)
    ax.text(end / 2, 2.0, "REPLY-blocked in MsgSend()", ha="center", va="center", fontsize=12.5)
    ax.barh(1.0, end, left=0, height=0.5, color=LOAD, edgecolor="none", alpha=0.85)
    ax.text(end / 2, 1.0, "runs, holding CPU 1", ha="center", va="center", fontsize=12.5, color="white",
            fontweight="bold")
    ax.barh(0.0, end, left=0, height=0.5, color=TINT[WRK], edgecolor=WRK, lw=2, ls=(0, (5, 3)))
    ax.text(end / 2, 0.0, "READY: has the request, cannot run", ha="center", va="center", fontsize=12.5)
    ax.axvline(0.02, color=BAD, lw=2, ls="--")
    ax.annotate("deadline: 20 ms", (0.02, 2.42), xytext=(0.12, 2.72), fontsize=12, color=BAD, fontweight="bold",
                va="center", arrowprops=dict(arrowstyle="-", color=BAD, lw=1))
    ax.plot([end], [2.0], marker="o", ms=10, color=SUP, mec="white", mew=1.5, zorder=5)
    ax.annotate("released: call 2899.8 ms", (end, 2.25), xytext=(end - 0.05, 2.72), ha="right", fontsize=12,
                color=SUP, fontweight="bold", va="center", arrowprops=dict(arrowstyle="-", color=SUP, lw=1))
    ax.set_yticks(list(lanes.values()), list(lanes.keys()), fontsize=12)
    ax.set_ylim(-0.5, 3.0)
    ax.set_xlim(-0.03, 3.15)
    ax.set_xlabel("seconds after the request was delivered (one run of step 7)")
    for s in ("top", "right", "left"):
        ax.spines[s].set_visible(False)
    ax.tick_params(axis="y", length=0)
    ax.grid(axis="x", color="#eceff3")
    ax.set_axisbelow(True)
    save(fig, "deadline-stall.png")


def helper_fix():
    fig, ax = canvas(10, 3.7, 10, 3.6)
    box(ax, 0.2, 1.2, 2.6, 2.2, SUP, "main loop", ["priority 18", "every 100 ms"])
    box(ax, 4.25, 1.2, 2.45, 2.2, SUP, "helper thread", ["priority 17", "makes the call"], title_size=14)
    box(ax, 7.9, 1.2, 1.95, 2.2, WRK, "worker", ["priority 10", "untrusted"], dashed=True)
    arrow(ax, (2.85, 2.75), (4.2, 2.75))
    ax.text(3.52, 2.9, "pulse:\n\"make the call\"", ha="center", va="bottom", fontsize=10)
    arrow(ax, (4.2, 1.85), (2.85, 1.85))
    ax.text(3.52, 1.7, "pulse:\n\"returned\"", ha="center", va="top", fontsize=10)
    arrow(ax, (6.75, 2.3), (7.85, 2.3), color=WRK)
    ax.text(7.3, 2.45, "MsgSend()", ha="center", va="bottom", fontsize=10.5, color=WRK)
    ax.add_patch(FancyBboxPatch((0.05, 0.05), 3.0, 0.85, boxstyle="round,pad=0,rounding_size=0.1", fc=TINT[SAFE],
                                ec="none"))
    ax.text(1.55, 0.47, "waits on its own channel:\n20 ms at most, then SAFE", ha="center", va="center",
            fontsize=11, color=INK)
    ax.text(6.6, 0.47, "if the worker never answers, only the helper is stuck", ha="center", va="center",
            fontsize=11.5, color=WRK, fontweight="bold")
    save(fig, "helper-thread.png")


if __name__ == "__main__":
    hero()
    priority_trap()
    deadline_stall()
    helper_fix()
