#!/usr/bin/env python3
"""Canary live dashboard (HOST-1): receives the target's UDP datagrams and
serves a web page that shows them. Python standard library only, so it runs
with the Mac's stock python3; open http://localhost:8080.

The target sends everything to 10.0.2.2:5555 (the Mac, from QEMU):
  CNRY3 ...   telemetry state at 50 Hz (target/telemetry; CNRY1/CNRY2 accepted)
  CNRYE ...   one per supervisor/eval event, re-sent for 1 s (target/telemetry)
  CNRYA ...   black box anchor every 1 s (target/blackbox)
Only one process can own the port, so this server also keeps the streams in
the same files as host/anchor_log.py (anchors: build/bb/anchors.txt,
telemetry: build/bb/telemetry.log, rotated at 50 MB). Run either this or
anchor_log.py, not both.

The server keeps the events (deduplicated by ring/index/tick) and adds two of
its own: KICK, when the plant's kick counter grows, and RESTART, when the
supervisor's tick goes back (a new run: its counters start from zero) or a
replay starts over. A RESTART clears the list, so the events shown always
add up to the counters. Every event gets a time on the target's clock, so the
page can place it on the chart where it happened, not where it arrived.

The page (index.html, next to this file) gets the newest state and the last
events through server-sent events (/stream, ~25 Hz); /params gives it the
plant and envelope constants from common/params.json (the single source);
/twin gives it the rule (c) twin traces of a recording, made from its black
box dump by twin_trace.py (none when live).

Usage: host/dashboard/dashboard.py [--udp 5555] [--http 8080] [--log-dir build/bb]
       host/dashboard/dashboard.py --replay docs/evidence/2026-11-25_telemetry_demo.log [--speed 1.0]
         (plays a recorded telemetry log in a loop instead of listening)
       ssh qnx tail -f /data/canary/log/live.log | host/dashboard/dashboard.py --stdin
         (optional, live without the Mac: datagram lines from stdin, see docs/BUILD.md)

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
from __future__ import annotations

import argparse
import json
import math
import os
import socket
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

HERE = Path(__file__).resolve().parent
PARAMS_JSON = HERE.parent.parent / "common" / "params.json"
STATE_TAGS = ("CNRY1", "CNRY2", "CNRY3")
REQUIRED = {"STATE": ("seq", "t_ns", "stick", "mode"), "CNRYE": ("ring", "idx", "tick", "stick", "t_ns", "type")}
MAX_EVENTS = 200

LOCK = threading.Lock()
STATS = {"telemetry": 0, "events": 0, "anchors": 0, "other": 0, "restarts": 0, "since": time.time()}


def parse(line: str) -> dict | None:
    """'CNRY3 k=v k=v ...' or 'CNRYE ...' -> dict (numbers converted); None otherwise."""
    parts = line.split()
    if not parts or parts[0] not in STATE_TAGS + ("CNRYE",):
        return None
    d = {"proto": parts[0]}
    for p in parts[1:]:
        k, _, v = p.partition("=")
        try:
            d[k] = int(v)
        except ValueError:
            try:
                x = float(v)
                d[k] = x if math.isfinite(x) else None  # NaN is not valid JSON for the browser
            except ValueError:
                d[k] = v
    return d


def load_params() -> dict:
    p = json.loads(PARAMS_JSON.read_text())
    return {
        "x_limit": p["plant"]["x_limit"], "half_length": p["plant"]["half_length"],
        "u_max": p["plant"]["u_max"], "x_max": p["envelope"]["x_max"],
        "c_max": p["lqr"]["c_max"], "c_in": p["lqr"]["c_in"],
        "period_s": p["timing"]["period_ns"] / 1e9, "d_ai_s": p["timing"]["d_ai_ns"] / 1e9, "t_prob_s": p["shadow"]["t_prob_ms"] / 1e3,
        "w_eval_s": p["shadow"]["w_eval_ms"] / 1e3, "r_min": p["shadow"]["r_min"],
        "rollout_period_s": p["shadow"]["rollout_period_ms"] / 1e3, "rollout_s": p["shadow"]["rollout_steps"] * p["timing"]["period_ns"] / 1e9,
    }


class Model:
    """Newest state plus the event history of the current run."""

    def __init__(self, src: str, period_s: float):
        self.src, self.period = src, period_s
        self.state: dict = {"seq": -1}
        self.events: list[dict] = []
        self.keys: set = set()
        self.run, self.next_id = 0, 1
        self.last_stick = None
        self.kick_n = None

    def _add(self, ev: dict):
        ev["id"] = self.next_id
        self.next_id += 1
        self.events.append(ev)
        self.events.sort(key=lambda e: (e["t"], e["id"]))
        del self.events[:-MAX_EVENTS]

    def restart(self, t: float, why: str):
        # the previous run's events go: the list must match the counters, which start again
        self.run += 1
        self.events = []
        self.keys.clear()
        self.kick_n = None
        STATS["restarts"] += 1
        self._add({"kind": "RESTART", "t": t, "why": why})

    def on_state(self, d: dict):
        t = d.get("t_ns", 0) / 1e9
        stick = d.get("stick", 0)
        with LOCK:
            if self.last_stick is not None and stick + 100 < self.last_stick:
                self.restart(t, "supervisor restarted: counters start from zero")
            self.last_stick = stick
            kn = d.get("kick_n")
            if kn is not None:
                if self.kick_n is not None and kn > self.kick_n:
                    back = (d.get("tick", 0) - d.get("kick_tick", 0)) * self.period
                    self._add({"kind": "KICK", "t": t - max(back, 0.0), "st": stick * self.period - max(back, 0.0),
                               "force": d.get("kick_f", 0.0)})
                self.kick_n = kn
            d["rx_t"] = time.time()
            d["run"], d["src"] = self.run, self.src
            self.state = d

    def on_event(self, d: dict):
        key = (d.get("ring"), d.get("idx"), d.get("tick"))
        with LOCK:
            if key in self.keys:
                return
            self.keys.add(key)
            back = (d.get("stick", 0) - d.get("tick", 0)) * self.period
            ev = {k: d.get(k) for k in ("ring", "idx", "tick", "type", "rule", "bits", "val", "ver")}
            ev["kind"] = "EV"
            ev["t"] = d.get("t_ns", 0) / 1e9 - max(back, 0.0)
            ev["st"] = d.get("tick", 0) * self.period   # supervisor clock, exact (its tick)
            self._add(ev)
        STATS["events"] += 1

    def snapshot(self, n_events: int = 60) -> str:
        with LOCK:
            out = dict(self.state)
            out["events"] = self.events[-n_events:]
            return json.dumps(out)

    def seq(self):
        with LOCK:
            return (self.state.get("seq"), self.next_id, self.run)


class Logger:
    def __init__(self, log_dir: str, tel_max_mb: float):
        Path(log_dir).mkdir(parents=True, exist_ok=True)
        self.anchors = open(Path(log_dir) / "anchors.txt", "a")
        self.tel_path = Path(log_dir) / "telemetry.log"
        self.tel = open(self.tel_path, "a")
        self.tel_max = tel_max_mb * 1e6

    def anchor(self, line):
        self.anchors.write(line + "\n")
        self.anchors.flush()

    def telemetry(self, line):
        self.tel.write(line + "\n")
        if self.tel.tell() > self.tel_max:
            self.tel.close()
            os.replace(self.tel_path, str(self.tel_path) + ".1")
            self.tel = open(self.tel_path, "a")


def feed(model: Model, line: str) -> dict | None:
    d = parse(line)
    if d is None:
        return None
    # a datagram cut short (or a partial line in a recording) must not look like a restart
    if any(d.get(k) is None for k in REQUIRED["CNRYE" if d["proto"] == "CNRYE" else "STATE"]):
        return None
    if d["proto"] == "CNRYE":
        model.on_event(d)
    else:
        STATS["telemetry"] += 1
        model.on_state(d)
    return d


def udp_loop(port: int, logger: Logger, model: Model):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("0.0.0.0", port))
    last_flush = time.time()
    while True:
        data, _ = s.recvfrom(4096)
        line = data.decode(errors="replace").strip()
        if line.startswith("CNRYA "):
            logger.anchor(line)
            STATS["anchors"] += 1
            continue
        if feed(model, line) is None:
            STATS["other"] += 1
            continue
        logger.telemetry(line)
        if time.time() - last_flush > 2:
            logger.tel.flush()
            last_flush = time.time()


def stdin_loop(model: Model):
    for line in sys.stdin:
        feed(model, line.strip())
    print("dashboard: end of stdin", file=sys.stderr, flush=True)


def replay_loop(path: str, speed: float, model: Model):
    first = True
    while True:
        prev_t = None
        with open(path) as f:
            for line in f:
                d = parse(line.strip())
                if d is None:
                    continue
                if d["proto"] != "CNRYE":
                    t = d.get("t_ns", 0) / 1e9
                    if prev_t is not None and t > prev_t:
                        time.sleep(min((t - prev_t) / speed, 1.0))
                    prev_t = t
                    if not first:
                        with LOCK:
                            model.last_stick = None
                            model.restart(t, "replay started over: counters start from zero")
                        first = True
                feed(model, line.strip())
        first = False
        time.sleep(1.0)  # loop the recording


def make_handler(model: Model, params: dict, twin: dict):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def _send(self, body: bytes, ctype: str):
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-cache")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            if self.path in ("/", "/index.html"):
                self._send((HERE / "index.html").read_bytes(), "text/html; charset=utf-8")
            elif self.path == "/state":
                self._send(model.snapshot().encode(), "application/json")
            elif self.path == "/params":
                self._send(json.dumps(params).encode(), "application/json")
            elif self.path == "/twin":
                self._send(json.dumps(twin).encode(), "application/json")
            elif self.path == "/stats":
                self._send(json.dumps(STATS).encode(), "application/json")
            elif self.path == "/stream":
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Cache-Control", "no-cache")
                self.end_headers()
                last = None
                try:
                    while True:
                        cur = model.seq()
                        if cur != last and cur[0] is not None and cur[0] >= 0:
                            last = cur
                            self.wfile.write(f"data: {model.snapshot()}\n\n".encode())
                            self.wfile.flush()
                        time.sleep(0.04)
                except (BrokenPipeError, ConnectionResetError):
                    return
            else:
                self.send_error(404)

    return Handler


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--udp", type=int, default=5555)
    ap.add_argument("--http", type=int, default=8080)
    ap.add_argument("--bind", default="127.0.0.1", help="HTTP address (default: this machine only)")
    ap.add_argument("--log-dir", default="build/bb")
    ap.add_argument("--tel-max-mb", type=float, default=50.0)
    ap.add_argument("--replay", help="play a telemetry log in a loop instead of listening on UDP")
    ap.add_argument("--speed", type=float, default=1.0)
    ap.add_argument("--twin", help="rule (c) twin traces (twin_trace.py); default for --replay: the recording's .twin.json if present")
    ap.add_argument("--target-label", default="QNX 8.0", help='shown as "Real QNX processes on ...", e.g. "QNX 8.0 in a virtual machine (QEMU/KVM)"')
    ap.add_argument("--stdin", action="store_true", help="read datagram lines from stdin instead of UDP (live)")
    args = ap.parse_args()
    params = load_params()
    params["target"] = args.target_label
    if args.replay:
        params["src_note"] = f"recording of a QNX run, played at {args.speed:g}×" + (" (real time)" if args.speed == 1 else "")
    if args.replay:
        model = Model("replay", params["period_s"])
        threading.Thread(target=replay_loop, args=(args.replay, args.speed, model), daemon=True).start()
        src = f"replay of {args.replay}"
    elif args.stdin:
        model = Model("live", params["period_s"])
        threading.Thread(target=stdin_loop, args=(model,), daemon=True).start()
        src = "stdin"
    else:
        model = Model("live", params["period_s"])
        logger = Logger(args.log_dir, args.tel_max_mb)
        threading.Thread(target=udp_loop, args=(args.udp, logger, model), daemon=True).start()
        src = f"udp/{args.udp} (anchors and telemetry logged in {args.log_dir})"
    twin_path = Path(args.twin) if args.twin else (Path(args.replay).with_suffix(".twin.json") if args.replay else None)
    twin = json.loads(twin_path.read_text()) if twin_path and twin_path.exists() else {"traces": []}
    httpd = ThreadingHTTPServer((args.bind, args.http), make_handler(model, params, twin))
    print(f"Canary dashboard: http://localhost:{args.http}  <- {src}", flush=True)
    httpd.serve_forever()


if __name__ == "__main__":
    sys.exit(main())
