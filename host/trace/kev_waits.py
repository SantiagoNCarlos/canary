#!/usr/bin/env python3
"""Who held the CPUs while a thread waited for one? (V1 diagnosis, QNX-1)

Reads the text that `traceprinter -f trace.kev` prints for a kernel trace taken
with `tracelogger -w` (wide events carry the priority of every thread state
change). For one process (normally the active ctrl_ai) it measures every
READY -> RUNNING wait, i.e. the time from "the supervisor's request made it
ready" to "it got a CPU", and for each wait longer than --min-us it adds up
what ran on each CPU meanwhile. A wait is time the request spends before
ctrl_ai even starts; with a 3 ms deadline, a wait of 3 ms is a V1.

Output: wait percentiles, the long waits one by one, CPU time per process
over the whole trace, and the long-wait time grouped into classes:
  critical path   supervisor (55), plant_sim, actuator_drv, ctrl_safe
  lower priority  a thread below the waiting one ran: on real hardware it
                  would have been preempted at once (under QEMU the IPI that
                  moves the waiting thread to that CPU is slow)
  kernel          procnto clock and IPI threads
  and one class per other process (io-sock, model_mgr, blackbox, ...).
With --svg it also draws a per-CPU timeline around the longest wait (or
--at seconds) as an SVG file.

Usage: host/trace/kev_waits.py trace.txt [--name ctrl_ai | --pid N] [--min-us 1000]
                               [--svg out.svg] [--at 5.35] [--window-ms 30] [--list]

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
from __future__ import annotations

import argparse
import collections
import re
import sys

EV_RE = re.compile(r"^t:0x([0-9a-f]+) CPU:(\d+) (\w+)\s*:(\S+)\s*(.*)$")
TH_RE = re.compile(r"pid:(\d+) tid:(\d+) priority:(\d+)")
CRITICAL = {"supervisor", "plant_sim", "actuator_drv", "ctrl_safe"}


def load(path: str):
    hz, names, tnames, events = None, {}, {}, []
    pending = None
    with open(path, errors="replace") as f:
        for line in f:
            if "TRACE_CYCLES_PER_SEC::" in line:
                hz = int(line.split("::")[1])
            m = EV_RE.match(line)
            if m:
                t, cpu, cls, ev, rest = int(m.group(1), 16), int(m.group(2)), m.group(3), m.group(4), m.group(5)
                pending = (ev, {})
                tm = TH_RE.search(rest) if cls == "THREAD" else None
                events.append((t, cpu, ev, *(map(int, tm.groups()) if tm else (None, None, None))))
                continue
            s = line.strip()
            if pending and ":" in s:  # multi-line event arguments
                k, _, v = s.partition(":")
                ev, d = pending
                d[k] = v
                if ev == "PROCCREATE_NAME" and "name" in d and "pid" in d:
                    names[int(d["pid"])] = d["name"].split("/")[-1]
                elif ev == "PROCTHREAD_NAME" and {"name", "pid", "tid"} <= d.keys():
                    tnames[(int(d["pid"]), int(d["tid"]))] = d["name"]
    if hz is None or not events:
        sys.exit(f"{path}: not traceprinter output")
    return hz, names, tnames, events


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("trace")
    ap.add_argument("--name", default="ctrl_ai", help="process to follow (every pid with that name)")
    ap.add_argument("--pid", type=int, help="follow this pid only (e.g. the active ctrl_ai)")
    ap.add_argument("--min-us", type=float, default=1000.0)
    ap.add_argument("--list", action="store_true", help="print every long wait")
    ap.add_argument("--svg", help="draw the CPUs around one wait")
    ap.add_argument("--at", type=float, help="time (s from the trace start) of the wait to draw; default the longest")
    ap.add_argument("--window-ms", type=float, default=30.0)
    a = ap.parse_args()

    hz, names, tnames, events = load(a.trace)
    us = lambda c: c * 1e6 / hz
    t0, t1 = events[0][0], events[-1][0]

    def nm(pid, tid):
        if pid == 1:
            return "procnto:" + tnames.get((1, tid), str(tid))
        return names.get(pid, str(pid))

    # what runs on each CPU: one segment per THRUNNING
    segs, run = collections.defaultdict(list), {}
    for t, cpu, ev, pid, tid, prio in events:
        if ev == "THRUNNING":
            if cpu in run:
                segs[cpu].append((run[cpu][0], t, *run[cpu][1]))
            run[cpu] = (t, (pid, tid, prio))
    for cpu, (s, p) in run.items():
        segs[cpu].append((s, t1, *p))

    pids = {a.pid} if a.pid else {p for p, n in names.items() if n == a.name}
    if not pids:
        sys.exit(f"no process named {a.name} in the trace")
    waits, ready = [], {}
    for t, cpu, ev, pid, tid, prio in events:
        if pid not in pids:
            continue
        if ev == "THREADY":
            ready.setdefault((pid, tid), (t, prio))
        elif ev == "THRUNNING" and (pid, tid) in ready:
            r, pr = ready.pop((pid, tid))
            waits.append((r, t, pid, tid, pr))
        else:
            ready.pop((pid, tid), None)
    if not waits:
        sys.exit("no READY -> RUNNING transitions for that process")
    lat = sorted(us(b - r) for r, b, *_ in waits)
    q = lambda p: lat[min(len(lat) - 1, int(p * len(lat)))]
    print(f"{a.trace}: {us(t1 - t0) / 1e6:.2f} s, {len(segs)} CPUs, following "
          f"{', '.join(f'{nm(p, 1)} pid {p}' for p in sorted(pids))}")
    print(f"READY -> RUNNING waits: n={len(lat)} p50={q(.5):.0f} us p99={q(.99):.0f} us max={lat[-1]:.0f} us; "
          f"> 1 ms: {sum(x > 1000 for x in lat)}, > 2 ms: {sum(x > 2000 for x in lat)}, > 3 ms: {sum(x > 3000 for x in lat)}")

    def occupancy(a_, b_):
        occ = collections.Counter()
        for cpu, ss in segs.items():
            for s0, s1, p, td, pr in ss:
                if s1 > a_ and s0 < b_:
                    occ[(cpu, nm(p, td), pr)] += us(min(s1, b_) - max(s0, a_))
        return occ

    def klass(n, pr, wprio):
        if pr < wprio:
            return "lower priority than the waiting thread (should have been preempted)"
        if n in CRITICAL:
            return "critical path (supervisor, plant_sim, actuator_drv, ctrl_safe)"
        if n.startswith(("procnto:clock", "procnto:ipi")):
            return "kernel clock / IPI threads"
        if n == "procnto:proc_pool_thread":
            return f"procnto serving a prio-{pr} client"
        return f"{n} (prio {pr})"

    classes = collections.Counter()
    long_waits = [w for w in waits if us(w[1] - w[0]) >= a.min_us]
    for r, b, pid, tid, wprio in long_waits:
        occ = occupancy(r, b)
        for (cpu, n, pr), v in occ.items():
            classes[klass(n, pr, wprio)] += v
        if a.list:
            top = ", ".join(f"cpu{c} {n}@{pr} {v:.0f}" for (c, n, pr), v in occ.most_common(6))
            print(f"  +{us(r - t0) / 1e6:7.3f} s wait {us(b - r):6.0f} us: {top}")

    allc = collections.Counter()
    for cpu, ss in segs.items():
        for s0, s1, p, td, pr in ss:
            allc[(nm(p, td), pr)] += us(s1 - s0)
    span = us(t1 - t0)
    print(f"\nCPU time over the whole trace (% of one CPU):")
    for (n, pr), v in allc.most_common(16):
        print(f"  {n:28s} prio {pr:3d} {v / 1e3:8.1f} ms {100 * v / span:5.1f} %")
    tot = sum(classes.values()) or 1
    print(f"\nWhile it waited >= {a.min_us:.0f} us ({len(long_waits)} waits), the CPUs ran:")
    for k, v in classes.most_common():
        print(f"  {k:70s} {v / 1e3:7.1f} ms {100 * v / tot:5.1f} %")

    if a.svg:
        w = max(waits, key=lambda w: w[1] - w[0]) if a.at is None else \
            min(waits, key=lambda w: abs(us(w[0] - t0) / 1e6 - a.at))
        draw(a.svg, w, segs, nm, us, t0, hz, a.window_ms)
        print(f"\ntimeline of the wait at +{us(w[0] - t0) / 1e6:.3f} s ({us(w[1] - w[0]):.0f} us) -> {a.svg}")


PALETTE = {"supervisor": "#2b6cb0", "plant_sim": "#2c7a7b", "actuator_drv": "#319795", "ctrl_safe": "#dd6b20",
           "ctrl_ai": "#2f855a", "io-sock": "#c53030", "model_mgr": "#805ad5", "procnto:proc_pool_thread": "#b794f4",
           "blackbox": "#975a16", "devb-eide": "#d69e2e", "telemetry": "#718096", "procnto:idle_cpu_0": "#edf2f7",
           "procnto:idle_cpu_1": "#edf2f7"}


def draw(path, w, segs, nm, us, t0, hz, window_ms):
    r, b = w[0], w[1]
    mid = (r + b) // 2
    half = int(window_ms / 2 * hz / 1e3)
    lo, hi = mid - half, mid + half
    W, L, lane, top = 1100, 150, 46, 70
    x = lambda t: L + (t - lo) * (W - L - 20) / (hi - lo)
    ncpu = len(segs)
    H = top + ncpu * (lane + 14) + 130
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" font-family="Helvetica,Arial,sans-serif" font-size="12">',
           f'<rect width="{W}" height="{H}" fill="white"/>',
           f'<text x="{L}" y="24" font-size="15" font-weight="bold">ctrl_ai waits {us(b - r) / 1e3:.2f} ms for a CPU '
           f'(trace +{us(r - t0) / 1e6:.3f} s): what each CPU ran meanwhile</text>',
           f'<text x="{L}" y="44" fill="#555">READY (request received) -> RUNNING; colour = process, label = name@priority; '
           f'{window_ms:.0f} ms window</text>']
    seen = {}
    for i, cpu in enumerate(sorted(segs)):
        y = top + i * (lane + 14)
        out.append(f'<text x="10" y="{y + lane / 2 + 4}">CPU {cpu}</text>')
        for s0, s1, p, td, pr in segs[cpu]:
            if s1 <= lo or s0 >= hi:
                continue
            n = nm(p, td)
            c = PALETTE.get(n, "#a0aec0")
            seen[n] = c
            xa, xb = x(max(s0, lo)), x(min(s1, hi))
            out.append(f'<rect x="{xa:.1f}" y="{y}" width="{max(xb - xa, 0.6):.1f}" height="{lane}" fill="{c}" stroke="white" stroke-width="0.3"/>')
            if xb - xa > 70:
                out.append(f'<text x="{xa + 3:.1f}" y="{y + lane / 2 + 4}" fill="{"#222" if n.startswith("procnto:idle") else "white"}">{n}@{pr}</text>')
    ya, yb = top - 8, top + ncpu * (lane + 14) - 6
    out.append(f'<rect x="{x(r):.1f}" y="{ya}" width="{x(b) - x(r):.1f}" height="{yb - ya}" fill="none" stroke="#e53e3e" stroke-width="2" stroke-dasharray="5,3"/>')
    out.append(f'<text x="{x(r):.1f}" y="{ya - 4}" fill="#e53e3e" font-weight="bold">ctrl_ai READY, not running</text>')
    for k in range(0, int(window_ms) + 1, 5):
        tx = lo + int(k * hz / 1e3)
        out.append(f'<line x1="{x(tx):.1f}" y1="{yb}" x2="{x(tx):.1f}" y2="{yb + 6}" stroke="#333"/>')
        out.append(f'<text x="{x(tx) - 10:.1f}" y="{yb + 20}">{k} ms</text>')
    lx, ly = L, yb + 45
    legend = {}
    for n, c in seen.items():
        legend.setdefault("idle" if n.startswith("procnto:idle") else n, c)
    for n, c in legend.items():
        out.append(f'<rect x="{lx}" y="{ly - 10}" width="12" height="12" fill="{c}" stroke="#999"/><text x="{lx + 16}" y="{ly}">{n}</text>')
        lx += 22 + 7 * len(n)
        if lx > W - 150:
            lx, ly = L, ly + 20
    out.append("</svg>")
    with open(path, "w") as f:
        f.write("\n".join(out))


if __name__ == "__main__":
    sys.exit(main())
