#!/usr/bin/env python3
"""Follow the supervisor's main thread through a kernel trace and show the tick
in which an AI request timed out (QNX-1): the MsgSend to ctrl_ai that is never
replied, the TimerTimeout that unblocks it, and what the supervisor did next in
the same tick (ctrl_safe's u_safe, the MsgSend to the actuator).

Input: traceprinter output of a wide-mode trace (tracelogger -w), e.g. from
target/scripts/trace_hang.sh. Every KER_CALL/KER_EXIT/COMM event is attributed
to the thread running on its CPU (the last THRUNNING there).

Usage: host/trace/kev_switch.py t.txt [--svg out.svg] [--ticks 2]

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
import argparse
import collections
import re
import sys

EV_RE = re.compile(r"^t:0x([0-9a-f]+) CPU:(\d+) (\w+)\s*:(\S+)\s*(.*)$")
TH_RE = re.compile(r"pid:(\d+) tid:(\d+) priority:(\d+)")
SND_RE = re.compile(r"rcvid:(0x[0-9a-f]+) pid:(\d+)")
ERR_RE = re.compile(r"ret_val:(-?\d+), errno:(\d+)")
LANES = ["supervisor", "ctrl_safe", "ctrl_ai", "actuator_drv", "plant_sim"]
ERRNO = {0: "EOK", 3: "ESRCH", 9: "EBADF", 260: "ETIMEDOUT"}


def load(path):
    hz, names, evs, cur = None, {}, [], None
    with open(path, errors="replace") as f:
        for line in f:
            if "TRACE_CYCLES_PER_SEC::" in line:
                hz = int(line.split("::")[1])
            m = EV_RE.match(line)
            if m:
                cur = {"t": int(m.group(1), 16), "cpu": int(m.group(2)), "cls": m.group(3),
                       "ev": m.group(4).split("/")[0], "rest": m.group(5), "a": {}}
                evs.append(cur)
                continue
            s = line.strip()
            if cur is not None and ":" in s:
                k, _, v = s.partition(":")
                cur["a"][k.strip()] = v.strip()
                if cur["ev"] == "PROCCREATE_NAME" and {"name", "pid"} <= cur["a"].keys():
                    names[int(cur["a"]["pid"])] = cur["a"]["name"].split("/")[-1]
    if hz is None or not evs:
        sys.exit(f"{path}: not traceprinter output")
    return hz, names, evs


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("trace")
    ap.add_argument("--svg", help="draw the processes around the timed-out tick")
    ap.add_argument("--png", help="same drawing as a PNG (needs matplotlib, e.g. host/.venv/bin/python)")
    ap.add_argument("--ticks", type=int, default=1, help="ticks to draw before and after (default 1)")
    a = ap.parse_args()
    hz, names, evs = load(a.trace)
    us = lambda c: c * 1e6 / hz
    pids = collections.defaultdict(set)
    for p, n in names.items():
        pids[n].add(p)
    if not pids["supervisor"]:
        sys.exit("no supervisor in the trace")
    sup = min(pids["supervisor"])
    nm = lambda p: "procnto" if p == 1 else names.get(p, str(p))

    # attribute events to the running thread; collect running segments per process
    run, segs, sup_main = {}, collections.defaultdict(list), None
    prio55 = collections.Counter()
    for e in evs:
        if e["ev"] == "THRUNNING":
            pid, tid, pr = map(int, TH_RE.search(e["rest"]).groups())
            if e["cpu"] in run:
                (s, (ppid, ptid, ppr)) = run[e["cpu"]]
                segs[ppid].append((s, e["t"], ptid, ppr, e["cpu"]))
            run[e["cpu"]] = (e["t"], (pid, tid, pr))
            if pid == sup and pr == 55:
                prio55[tid] += 1
        e["who"] = run.get(e["cpu"], (0, (None, None, None)))[1]
    sup_main = prio55.most_common(1)[0][0]

    # the supervisor main thread's timeline
    tl, pending = [], None
    for e in evs:
        pid, tid, _ = e["who"]
        if e["cls"] == "SYSTEM" and e["ev"] == "TIMER":
            m = re.search(r"pid:(\d+) tid:(\d+)", e["rest"])
            if m and (int(m.group(1)), int(m.group(2))) == (sup, sup_main):
                tl.append((e["t"], "timer fires", "TimerTimeout expired: kernel unblocks the send"))
            continue
        if e["cls"] == "THREAD" and e["ev"] in ("THREPLY", "THSEND", "THREADY", "THRECEIVE", "THRUNNING"):
            p2, t2, pr2 = map(int, TH_RE.search(e["rest"]).groups())
            if (p2, t2) == (sup, sup_main):
                tl.append((e["t"], e["ev"], ""))
            continue
        if (pid, tid) != (sup, sup_main):
            continue
        if e["cls"] == "KER_CALL" and e["ev"] in ("MSG_SENDV", "MSG_SENDVNC", "TIMER_TIMEOUT"):
            pending = e
            d = f"{int(e['a'].get('ntime(nsec)', 0)) / 1000:.0f} us" if e["ev"] == "TIMER_TIMEOUT" else ""
            tl.append((e["t"], "call " + e["ev"], d))
        elif e["ev"] == "SND_MESSAGE":
            m = SND_RE.search(e["rest"])
            tl.append((e["t"], "send to", nm(int(m.group(2)))))
        elif e["cls"] == "KER_EXIT" and e["ev"] in ("MSG_SENDV", "MSG_SENDVNC"):
            m = ERR_RE.search(e["rest"])
            st = f"-1 errno {m.group(2)}" if m else e["a"].get("status", "?")
            tl.append((e["t"], "exit " + e["ev"], st))
        elif e["cls"] == "KER_EXIT" and e["ev"].startswith("MSG_RECEIVE"):
            tl.append((e["t"], "exit " + e["ev"], "rcvid " + e["a"].get("rcvid", "?")))

    # ticks start at each return from MsgReceive (the timer pulse)
    starts = [i for i, x in enumerate(tl) if x[1].startswith("exit MSG_RECEIVE")]
    ticks = [tl[s:e] for s, e in zip(starts, starts[1:] + [len(tl)])]
    bad = None
    for k, tk in enumerate(ticks):
        dest = None
        for i, (t, what, d) in enumerate(tk):
            if what == "send to":
                dest = d
            if what.startswith("exit MSG_SEND") and dest == "ctrl_ai" and d.startswith("-1"):
                bad = k
                break
        if bad is not None:
            break
    if bad is None:
        # fall back to the longest MsgSend to ctrl_ai
        sys.exit("no failed MsgSend to ctrl_ai found in the trace")

    print(f"{a.trace}: supervisor pid {sup} main tid {sup_main}; ctrl_ai pids {sorted(pids['ctrl_ai'])}")
    for k in range(max(0, bad - a.ticks), min(len(ticks), bad + a.ticks + 1)):
        tk = ticks[k]
        t0 = tk[0][0]
        tag = "  <- AI request timed out" if k == bad else ""
        print(f"\ntick at +{us(t0 - evs[0]['t']) / 1e6:.6f} s{tag}")
        for t, what, d in tk:
            if what in ("THRUNNING", "THREADY"):
                continue
            if what.startswith("exit MSG_SEND"):
                if d.startswith("-1 errno "):
                    n = int(d.split()[-1])
                    d = f"returns -1, errno {n} ({ERRNO.get(n, '?')})"
                else:
                    d = f"returns {d} (replied)"
            print(f"  {us(t - t0):8.1f} us  {what:22s} {d}")

    if a.svg:
        draw(a.svg, ticks, bad, a.ticks, segs, pids, us, evs[0]["t"])
        print(f"\ntimeline -> {a.svg}")
    if a.png:
        draw_png(a.png, ticks, bad, a.ticks, segs, pids, us)
        print(f"\ntimeline -> {a.png}")


def draw_png(path, ticks, bad, n, segs, pids, us):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    lo = ticks[max(0, bad - n)][0][0]
    last = ticks[min(len(ticks) - 1, bad + n)]
    hi = last[-1][0] + (last[-1][0] - last[0][0]) // 4 + 1
    ms = lambda c: us(c - lo) / 1000
    col = {"supervisor": "#2a6fdb", "ctrl_safe": "#1a9e5a", "ctrl_ai": "#d94040",
           "actuator_drv": "#8a5bd6", "plant_sim": "#d98a1a"}
    fig, ax = plt.subplots(figsize=(12, 3.6), dpi=150)
    for i, name in enumerate(LANES):
        y = len(LANES) - 1 - i
        bars = [(ms(max(s, lo)), max(0.004, ms(min(e, hi)) - ms(max(s, lo))))
                for p in pids.get(name, ()) for s, e, *_ in segs.get(p, ()) if e >= lo and s <= hi]
        ax.broken_barh(bars, (y - 0.35, 0.7), color=col[name])
    for k in range(max(0, bad - n), min(len(ticks), bad + n + 1)):
        ax.axvline(ms(ticks[k][0][0]), color="#999", ls="--", lw=0.8)
    tk, dest, s_ai = ticks[bad], None, None
    ysup = len(LANES) - 1
    for t, what, d in tk:
        if what == "send to":
            dest = d
            if d == "ctrl_ai" and s_ai is None:
                s_ai = t
        if what.startswith("exit MSG_SEND") and dest == "ctrl_ai" and s_ai is not None and d.startswith("-1"):
            ax.annotate("", xy=(ms(t), ysup + 0.55), xytext=(ms(s_ai), ysup + 0.55),
                        arrowprops=dict(arrowstyle="->", color="#d94040", lw=1.5))
            ax.text(ms(s_ai), ysup + 0.7, f"MsgSend to ctrl_ai: no reply, TimerTimeout -> ETIMEDOUT after "
                    f"{us(t - s_ai) / 1000:.2f} ms; u_safe to the actuator in the same tick",
                    color="#d94040", fontsize=8)
        if what == "send to" and d == "actuator_drv" and s_ai is not None:
            ax.annotate("u_safe", xy=(ms(t), ysup - 0.4), xytext=(ms(t) + 0.3, ysup - 1.0), fontsize=8,
                        color="#1a9e5a", arrowprops=dict(arrowstyle="->", color="#1a9e5a"))
            s_ai = float("inf")
    ax.set_yticks(range(len(LANES)))
    ax.set_yticklabels(list(reversed(LANES)))
    ax.set_ylim(-0.6, len(LANES) + 0.4)
    ax.set_xlim(0, ms(hi))
    ax.set_xlabel("ms (dashed lines: 10 ms supervisor ticks)")
    ax.set_title("QNX 8.0 on QEMU/KVM: CPU time per process around the tick whose AI request timed out (QNX-1)", fontsize=10)
    fig.tight_layout()
    fig.savefig(path)


def draw(path, ticks, bad, n, segs, pids, us, tz):
    lo = ticks[max(0, bad - n)][0][0]
    hi_tick = ticks[min(len(ticks) - 1, bad + n)]
    hi = hi_tick[-1][0] + (hi_tick[-1][0] - hi_tick[0][0]) // 4 + 1
    W, L, R, LH = 1100, 120, 20, 34
    H = 70 + LH * len(LANES) + 40
    x = lambda t: L + (t - lo) * (W - L - R) / (hi - lo)
    col = {"supervisor": "#2a6fdb", "ctrl_safe": "#1a9e5a", "ctrl_ai": "#d94040",
           "actuator_drv": "#8a5bd6", "plant_sim": "#d98a1a"}
    o = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" font-family="Helvetica,Arial,sans-serif" font-size="12">',
         f'<rect width="{W}" height="{H}" fill="#fff"/>',
         f'<text x="{L}" y="20" font-size="14" font-weight="bold">CPU time of each process around the tick whose AI request timed out (QNX-1)</text>']
    for i, name in enumerate(LANES):
        y = 50 + i * LH
        o.append(f'<text x="8" y="{y + 16}">{name}</text>')
        o.append(f'<line x1="{L}" y1="{y + 22}" x2="{W - R}" y2="{y + 22}" stroke="#ddd"/>')
        for p in pids.get(name, ()):
            for s, e, tid, pr, cpu in segs.get(p, ()):
                if e < lo or s > hi:
                    continue
                o.append(f'<rect x="{x(max(s, lo)):.1f}" y="{y + 4}" width="{max(1.0, x(min(e, hi)) - x(max(s, lo))):.1f}" '
                         f'height="18" fill="{col[name]}"><title>{name} tid {tid} prio {pr} CPU {cpu}</title></rect>')
    # tick boundaries and the timed-out request
    ytop, ybot = 40, 50 + LH * len(LANES)
    for k in range(max(0, bad - n), min(len(ticks), bad + n + 1)):
        t0 = ticks[k][0][0]
        o.append(f'<line x1="{x(t0):.1f}" y1="{ytop}" x2="{x(t0):.1f}" y2="{ybot}" stroke="#999" stroke-dasharray="3,3"/>')
        o.append(f'<text x="{x(t0) + 3:.1f}" y="{ytop + 8}" fill="#666" font-size="10">tick</text>')
    tk, dest, s_ai = ticks[bad], None, None
    for t, what, d in tk:
        if what == "send to":
            dest = d
            if d == "ctrl_ai":
                s_ai = t
        if what.startswith("exit MSG_SEND") and dest == "ctrl_ai" and s_ai is not None:
            y = 50 + LANES.index("supervisor") * LH + 30
            o.append(f'<line x1="{x(s_ai):.1f}" y1="{y}" x2="{x(t):.1f}" y2="{y}" stroke="#d94040" stroke-width="2"/>')
            o.append(f'<text x="{x(s_ai):.1f}" y="{y + 12}" fill="#d94040" font-size="11">MsgSend to ctrl_ai, no reply: '
                     f'TimerTimeout fires after {us(t - s_ai) / 1000:.2f} ms (ETIMEDOUT)</text>')
            dest = None
    ms = lambda c: us(c) / 1000
    for k in range(0, int(ms(hi - lo)) + 1, 2):
        xx = x(lo + k * (hi - lo) / ms(hi - lo))
        o.append(f'<text x="{xx:.1f}" y="{H - 12}" fill="#666" font-size="10">{k} ms</text>')
    o.append("</svg>")
    with open(path, "w") as f:
        f.write("\n".join(o))


if __name__ == "__main__":
    main()
