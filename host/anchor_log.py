#!/usr/bin/env python3
"""Receive the black box anchors (CNRYA datagrams) on UDP and append them to a file.

The blackbox process on the target sends, every second, one line
"CNRYA seq=<n> tick=<t> t_ns=<ns> hash=<64 hex>" to the telemetry host and port
(10.0.2.2:5555 from QEMU, i.e. this Mac). Keeping these lines outside the target
lets host/bbverify.py --anchors detect a dump whose whole tail was re-chained.
Telemetry lines (CNRY1) on the same port are ignored here.

Usage: host/anchor_log.py [--port 5555] [--out build/bb/anchors.txt]

Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
"""
import argparse
import socket
import sys
from pathlib import Path


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--port", type=int, default=5555)
    ap.add_argument("--out", default="build/bb/anchors.txt")
    args = ap.parse_args()
    Path(args.out).parent.mkdir(parents=True, exist_ok=True)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("0.0.0.0", args.port))
    print(f"listening on udp/{args.port}, anchors -> {args.out}")
    with open(args.out, "a") as f:
        while True:
            data, _ = s.recvfrom(2048)
            line = data.decode(errors="replace").strip()
            if line.startswith("CNRYA "):
                f.write(line + "\n")
                f.flush()
                print(line)


if __name__ == "__main__":
    sys.exit(main())
