#!/usr/bin/env python3
"""Canary live dashboard (HOST-1): receives the target's UDP datagrams and
serves a web page that shows them. Python standard library only, so it runs
with the Mac's stock python3; open http://localhost:8080.

The target sends everything to 10.0.2.2:5555 (the Mac, from QEMU):
  CNRY2 ...   telemetry at 50 Hz (target/telemetry; CNRY1 is accepted too)
  CNRYA ...   black box anchor every 1 s (target/blackbox)
Only one process can own the port, so this server also keeps both streams in
the same files as host/anchor_log.py (anchors: build/bb/anchors.txt,
telemetry: build/bb/telemetry.log, rotated at 50 MB). Run either this or
anchor_log.py, not both.

The page (index.html, next to this file) gets the newest state through
server-sent events (/stream, ~25 Hz): cart-pole animation, who commands
(AI / PROBATION / SAFE) with the model versions, the forces u_ai, u_shadow,
u_safe and u_applied over the last 10 s on a mode timeline, the shadow's
score, counters and the latest events.

Usage: host/dashboard/dashboard.py [--udp 5555] [--http 8080] [--log-dir build/bb]
       host/dashboard/dashboard.py --replay build/bb/telemetry.log [--speed 1.0]
         (plays a recorded telemetry log instead of listening: tests, video)

Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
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
STATE = {"seq": -1}
LOCK = threading.Lock()
STATS = {"telemetry": 0, "anchors": 0, "other": 0, "since": time.time()}


def parse(line: str) -> dict | None:
    """'CNRY2 k=v k=v ...' -> dict (numbers converted); None if not telemetry."""
    parts = line.split()
    if not parts or parts[0] not in ("CNRY1", "CNRY2"):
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
    d["rx_t"] = time.time()
    return d


def publish(d: dict):
    with LOCK:
        STATE.clear()
        STATE.update(d)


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


def udp_loop(port: int, logger: Logger):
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
        d = parse(line)
        if d is None:
            STATS["other"] += 1
            continue
        logger.telemetry(line)
        STATS["telemetry"] += 1
        publish(d)
        if time.time() - last_flush > 2:
            logger.tel.flush()
            last_flush = time.time()


def replay_loop(path: str, speed: float):
    while True:
        prev_t = None
        with open(path) as f:
            for line in f:
                d = parse(line.strip())
                if d is None:
                    continue
                t = d.get("t_ns", 0) / 1e9
                if prev_t is not None and t > prev_t:
                    time.sleep(min((t - prev_t) / speed, 1.0))
                prev_t = t
                STATS["telemetry"] += 1
                publish(d)
        time.sleep(1.0)  # loop the recording


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        if self.path in ("/", "/index.html"):
            body = (HERE / "index.html").read_bytes()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == "/state":
            with LOCK:
                body = json.dumps(STATE).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.end_headers()
            self.wfile.write(body)
        elif self.path == "/stats":
            body = json.dumps(STATS).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.end_headers()
            self.wfile.write(body)
        elif self.path == "/stream":
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-cache")
            self.end_headers()
            last = None
            try:
                while True:
                    with LOCK:
                        seq = STATE.get("seq")
                        body = json.dumps(STATE) if seq != last else None
                    if body is not None:
                        last = seq
                        self.wfile.write(f"data: {body}\n\n".encode())
                        self.wfile.flush()
                    time.sleep(0.04)
            except (BrokenPipeError, ConnectionResetError):
                return
        else:
            self.send_error(404)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--udp", type=int, default=5555)
    ap.add_argument("--http", type=int, default=8080)
    ap.add_argument("--bind", default="127.0.0.1", help="HTTP address (default: this machine only)")
    ap.add_argument("--log-dir", default="build/bb")
    ap.add_argument("--tel-max-mb", type=float, default=50.0)
    ap.add_argument("--replay", help="play a telemetry log instead of listening on UDP")
    ap.add_argument("--speed", type=float, default=1.0)
    args = ap.parse_args()
    if args.replay:
        threading.Thread(target=replay_loop, args=(args.replay, args.speed), daemon=True).start()
        src = f"replay of {args.replay}"
    else:
        logger = Logger(args.log_dir, args.tel_max_mb)
        threading.Thread(target=udp_loop, args=(args.udp, logger), daemon=True).start()
        src = f"udp/{args.udp} (anchors and telemetry logged in {args.log_dir})"
    httpd = ThreadingHTTPServer((args.bind, args.http), Handler)
    print(f"Canary dashboard: http://localhost:{args.http}  <- {src}", flush=True)
    httpd.serve_forever()


if __name__ == "__main__":
    sys.exit(main())
