#!/usr/bin/env python3
"""Receive Canary's UDP datagrams on the Mac and keep them: black box anchors
and telemetry, each in its own file.

Both arrive on the same port (10.0.2.2:5555 from QEMU, i.e. this Mac):
  CNRYA seq=<n> tick=<t> t_ns=<ns> hash=<64 hex>    blackbox anchor, every 1 s
  CNRY3 seq=... t_ns=... mode=... ...                telemetry state, 50 Hz (TEL-1; CNRY1/2 too)
  CNRYE ring=s idx=... type=... ...                  telemetry event, one per event (kept with the state)
Keeping the anchors outside the target lets host/bbverify.py --anchors detect
a dump whose whole tail was re-chained. Telemetry is rotated at --tel-max-mb
(the previous file is kept as <file>.1). Every 10 s one summary line is
printed: datagrams of each kind and the telemetry rate.

Usage: host/anchor_log.py [--port 5555] [--out build/bb/anchors.txt]
                          [--tel-out build/bb/telemetry.log] [--tel-max-mb 50]

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
import argparse
import os
import socket
import sys
import time
from pathlib import Path


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--port", type=int, default=5555)
    ap.add_argument("--out", default="build/bb/anchors.txt")
    ap.add_argument("--tel-out", default="build/bb/telemetry.log")
    ap.add_argument("--tel-max-mb", type=float, default=50.0)
    args = ap.parse_args()
    for p in (args.out, args.tel_out):
        Path(p).parent.mkdir(parents=True, exist_ok=True)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("0.0.0.0", args.port))
    s.settimeout(1.0)
    print(f"listening on udp/{args.port}: anchors -> {args.out}, telemetry -> {args.tel_out}", flush=True)
    anchors = open(args.out, "a")
    tel = open(args.tel_out, "a")
    n_a = n_t = n_other = 0
    t_last, n_t_last = time.time(), 0
    while True:
        try:
            data, _ = s.recvfrom(4096)
            line = data.decode(errors="replace").strip()
            if line.startswith("CNRYA "):
                anchors.write(line + "\n")
                anchors.flush()
                n_a += 1
            elif line.startswith(("CNRY1 ", "CNRY2 ", "CNRY3 ", "CNRYE ")):
                tel.write(line + "\n")
                n_t += 1
                if tel.tell() > args.tel_max_mb * 1e6:
                    tel.close()
                    os.replace(args.tel_out, args.tel_out + ".1")
                    tel = open(args.tel_out, "a")
            else:
                n_other += 1
        except socket.timeout:
            pass
        now = time.time()
        if now - t_last >= 10.0:
            tel.flush()
            rate = (n_t - n_t_last) / (now - t_last)
            print(f"{time.strftime('%H:%M:%S')} anchors {n_a}, telemetry {n_t} ({rate:.1f}/s), other {n_other}",
                  flush=True)
            t_last, n_t_last = now, n_t


if __name__ == "__main__":
    sys.exit(main())
