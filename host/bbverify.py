#!/usr/bin/env python3
"""Verify a Canary black box dump (BB-3) and summarize it.

A dump (written by target/blackbox) is a 112-byte header followed by
consecutive 256-byte records (layout: common/canary_bb.h). Every record
carries prev_hash and hash = SHA-256(record without its hash field). This
tool checks, for every record:
  - the record's own hash
  - seq is consecutive
  - prev_hash equals the previous record's hash (the first record of the
    chain, seq 0, must point at the genesis hash in the header)
and reports the first record where any of these fails, by seq and file
offset. It then prints the time span, the mode timeline and every event.

With --anchors FILE it also compares the dump with external anchors: the
(seq, hash) pairs the blackbox process publishes every second in slog2
("blackbox: anchor seq N hash H") and over UDP ("CNRYA seq=N ... hash=H",
host/anchor_log.py). Every line of FILE that has a seq and a 64-digit hash
counts. A record whose hash differs from an anchor means the chain was
rewritten at or before that record, even if the dump is consistent in itself
(a forger can re-hash a whole tail, but not an anchor already published).

Usage: host/bbverify.py dump.bin [--anchors FILE] [--events] [--csv out.csv] [--plot out.png]
Exit status: 0 chain intact, 1 chain broken or anchor mismatch, 2 bad file.

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
from __future__ import annotations

import argparse
import hashlib
import re
import struct
import sys

HDR = struct.Struct("<IIIIQQ24s32s24s")          # 112 bytes
REC = struct.Struct("<QQQIIIIII16s16s4d4dQHHId16sII32s32s")  # 256 bytes
DUMP_MAGIC = 0x31444243
REC_SIZE = 256
HASHED = 224

MODES = {0: "AI", 1: "SAFE", 2: "PROBATION", 3: "ESTOP"}
REC_TYPES = {1: "TICK", 2: "EVENT", 3: "START"}
EVENTS = ["NONE", "SAFE", "RECOVER", "EXCURSION", "VERDICT", "PROMOTE", "STABLE", "ROLLBACK", "SHADOW",
          "REJECT", "LOST", "RECONNECT", "HAM", "HANG"]
VERDICTS = ["NOT_GUILTY", "GUILTY", "INCIDENT", "INCONCLUSIVE"]


def cstr(b: bytes) -> str:
    return b.split(b"\0", 1)[0].decode(errors="replace")


def parse(raw: bytes) -> dict:
    f = REC.unpack(raw)
    return {
        "seq": f[0], "tick": f[1], "t_ns": f[2], "type": f[3], "mode": f[4], "viol": f[5], "guilty": f[6],
        "ai_rtt_us": f[7], "wake_late_us": f[8], "active": cstr(f[9]), "shadow": cstr(f[10]),
        "x": f[11:15], "u_ai": f[15], "u_shadow": f[16], "u_safe": f[17], "u_applied": f[18],
        "ev": {"tick": f[19], "type": f[20], "rule": f[21], "bits": f[22], "value": f[23], "ver": cstr(f[24])},
        "ai_service_us": f[25], "ai_prev_service_us": f[26],
        "prev_hash": f[27], "hash": f[28],
    }


def describe_event(r: dict) -> str:
    e = r["ev"]
    name = EVENTS[e["type"]] if e["type"] < len(EVENTS) else f"event{e['type']}"
    extra = ""
    if name == "VERDICT":
        extra = f" rule (c): {VERDICTS[e['bits'] & 3]}, V(x0)={e['value']:.1f}"
    elif name == "HAM":
        extra = " died" if e["bits"] == 1 else " missed its heartbeat"
    elif name in ("SAFE", "ROLLBACK", "REJECT"):
        rule = {0: "-", 1: "a", 2: "b", 3: "c", 4: "rollouts", 5: "lost"}.get(e["rule"], str(e["rule"]))
        extra = f" rule {rule}, bits 0x{e['bits']:x}"
    elif name == "HANG":
        extra = f" pid {e['bits']}: kill requested"
    elif name in ("EXCURSION", "RECOVER"):
        extra = f" V={e['value']:.1f}"
    return f"{name:<9} {e['ver']:<4}{extra}"


def verify(path: str):
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < HDR.size:
        return None, "file shorter than the header"
    h = HDR.unpack_from(data)
    magic, version, rec_size, count, first_seq, t_ns, reason, genesis = h[:8]
    if magic != DUMP_MAGIC or rec_size != REC_SIZE:
        return None, f"not a Canary black box dump (magic {magic:#x}, rec_size {rec_size})"
    if len(data) != HDR.size + count * REC_SIZE:
        return None, f"size mismatch: header says {count} records, file has {(len(data) - HDR.size) / REC_SIZE:.1f}"
    recs, error = [], None
    prev = None
    for i in range(count):
        off = HDR.size + i * REC_SIZE
        raw = data[off:off + REC_SIZE]
        r = parse(raw)
        r["offset"] = off
        recs.append(r)
        if error:
            continue
        if hashlib.sha256(raw[:HASHED]).digest() != r["hash"]:
            error = f"record seq {r['seq']} (index {i}, offset {off}): content does not match its hash (altered)"
        elif r["seq"] != first_seq + i:
            error = f"record index {i} (offset {off}): seq {r['seq']}, expected {first_seq + i} (missing or reordered)"
        elif prev is not None and r["prev_hash"] != prev["hash"]:
            error = f"record seq {r['seq']} (index {i}, offset {off}): prev_hash does not match record {prev['seq']}"
        elif prev is None and r["seq"] == 0 and r["prev_hash"] != genesis:
            error = f"record seq 0 (offset {off}): prev_hash is not the genesis hash"
        prev = r
    info = {"count": count, "first_seq": first_seq, "reason": cstr(reason), "t_ns": t_ns, "recs": recs}
    return info, error


ANCHOR_RE = re.compile(r"seq[= ](\d+)\b.*?hash[= ]([0-9a-f]{64})")


def load_anchors(path: str) -> dict:
    anchors = {}
    with open(path) as f:
        for line in f:
            m = ANCHOR_RE.search(line)
            if m:
                anchors[int(m.group(1))] = bytes.fromhex(m.group(2))
    return anchors


def check_anchors(info: dict, anchors: dict):
    """(matched, error): compare every anchor inside the dump's seq range."""
    by_seq = {r["seq"]: r for r in info["recs"]}
    matched, last_ok = 0, None
    for seq in sorted(anchors):
        r = by_seq.get(seq)
        if r is None:
            continue
        if r["hash"] != anchors[seq]:
            since = f"; the last matching anchor is seq {last_ok}" if last_ok is not None else ""
            return matched, (f"record seq {seq} (offset {r['offset']}) differs from the external anchor: the chain"
                             f" was rewritten at or before seq {seq}{since}")
        matched += 1
        last_ok = seq
    return matched, None


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("dump")
    ap.add_argument("--anchors", help="file with external anchors (slog2 or CNRYA lines)")
    ap.add_argument("--events", action="store_true", help="list every event record")
    ap.add_argument("--v1", type=int, metavar="N", help="for every blamed V1 tick, show it and the N ticks before it")
    ap.add_argument("--csv", help="write the tick records as CSV")
    ap.add_argument("--plot", help="plot theta, u and the mode timeline (needs matplotlib)")
    args = ap.parse_args()
    info, error = verify(args.dump)
    if info is None:
        print(f"{args.dump}: {error}")
        return 2
    recs = info["recs"]
    ticks = [r for r in recs if r["type"] == 1]
    events = [r for r in recs if r["type"] == 2]
    starts = [r for r in recs if r["type"] == 3]
    span = (recs[-1]["t_ns"] - recs[0]["t_ns"]) / 1e9 if recs else 0.0
    print(f"{args.dump}: reason {info['reason']!r}, {info['count']} records, seq {info['first_seq']}.."
          f"{info['first_seq'] + info['count'] - 1}, {span:.2f} s, {len(ticks)} ticks, {len(events)} events,"
          f" {len(starts)} supervisor start(s)")
    if recs:
        last = recs[-1]
        print(f"last record: seq {last['seq']} tick {last['tick']} {REC_TYPES.get(last['type'], '?')}"
              f" mode {MODES.get(last['mode'], '?')} active {last['active'] or '-'}")
    runs, cur = [], None
    for r in ticks:
        m = MODES.get(r["mode"], "?")
        if cur is None or cur[0] != m:
            cur = [m, r["tick"], r["tick"]]
            runs.append(cur)
        cur[2] = r["tick"]
    if runs:
        print("modes: " + ", ".join(f"{m} {a}-{b}" for m, a, b in runs[:12]) + (" ..." if len(runs) > 12 else ""))
    if args.events or len(events) <= 20:
        for r in events:
            print(f"  seq {r['seq']:>8} tick {r['tick']:>7}  {describe_event(r)}")
    if args.v1 is not None:
        for i, r in enumerate(recs):
            if r["type"] == 1 and r["guilty"] & 1 and not (i > 0 and recs[i - 1]["type"] == 1 and recs[i - 1]["guilty"] & 1):
                print(f"V1 blamed at tick {r['tick']} (seq {r['seq']}), active {r['active'] or '-'}, shadow {r['shadow'] or '-'}:")
                print("    tick  type   mode       viol guilty  ai_rtt_us  wake_late_us  svc_us  prev_svc_us")
                for q in recs[max(0, i - args.v1 * 2):i + 2]:
                    if q["type"] == 1 and r["tick"] - args.v1 <= q["tick"] <= r["tick"] + 1:
                        print(f"  {q['tick']:>7}  TICK   {MODES.get(q['mode'], '?'):<9} 0x{q['viol']:02x}   0x{q['guilty']:02x}"
                              f"  {q['ai_rtt_us']:>9}  {q['wake_late_us']:>12}  {q['ai_service_us']:>6}  {q['ai_prev_service_us']:>11}")
                    elif q["type"] == 2 and r["tick"] - 200 <= q["tick"] <= r["tick"] + 1:
                        print(f"  {q['tick']:>7}  EVENT  {describe_event(q)}")
                near = [q for q in recs if q["type"] == 2 and abs(q["tick"] - r["tick"]) <= 200]
                print(f"  events within +-2 s: {', '.join(describe_event(q).split()[0] + ' ' + q['ev']['ver'] for q in near) or 'none'}")
    if args.csv:
        with open(args.csv, "w") as f:
            f.write("seq,tick,t_ns,mode,active,viol,guilty,x,x_dot,theta,theta_dot,u_ai,u_shadow,u_safe,u_applied,ai_rtt_us,"
                    "wake_late_us,ai_service_us,ai_prev_service_us\n")
            for r in ticks:
                f.write(f"{r['seq']},{r['tick']},{r['t_ns']},{r['mode']},{r['active']},{r['viol']},{r['guilty']},"
                        + ",".join(f"{v:.6g}" for v in r["x"])
                        + f",{r['u_ai']:.6g},{r['u_shadow']:.6g},{r['u_safe']:.6g},{r['u_applied']:.6g},{r['ai_rtt_us']},"
                        f"{r['wake_late_us']},{r['ai_service_us']},{r['ai_prev_service_us']}\n")
    if args.plot and ticks:
        import matplotlib

        matplotlib.use("Agg")
        import matplotlib.pyplot as plt

        t = [(r["t_ns"] - ticks[0]["t_ns"]) / 1e9 for r in ticks]
        fig, ax = plt.subplots(3, 1, figsize=(9, 6), sharex=True, dpi=120)
        ax[0].plot(t, [r["x"][2] for r in ticks], lw=1)
        ax[0].set_ylabel("theta [rad]")
        ax[1].plot(t, [r["u_applied"] for r in ticks], lw=1, label="u_applied")
        ax[1].plot(t, [r["u_safe"] for r in ticks], lw=0.8, ls="--", label="u_safe")
        ax[1].set_ylabel("u [N]")
        ax[1].legend(fontsize=7)
        ax[2].step(t, [r["mode"] for r in ticks], where="post")
        ax[2].set_yticks([0, 1, 2], ["AI", "SAFE", "PROB"])
        ax[2].set_xlabel("s")
        for r in events:
            x = (r["t_ns"] - ticks[0]["t_ns"]) / 1e9
            for a in ax:
                a.axvline(x, color="#c0392b", lw=0.6, alpha=0.6)
        fig.tight_layout()
        fig.savefig(args.plot)
    if error:
        print(f"CHAIN BROKEN: {error}")
        return 1
    print("chain OK: every record matches its hash and links to its predecessor")
    if args.anchors:
        anchors = load_anchors(args.anchors)
        matched, aerr = check_anchors(info, anchors)
        if aerr:
            print(f"ANCHOR MISMATCH: {aerr}")
            return 1
        if matched == 0:
            print(f"anchors: none of the {len(anchors)} anchors falls inside this dump")
        else:
            print(f"anchors OK: {matched} external anchor(s) inside the dump match")
    return 0


if __name__ == "__main__":
    sys.exit(main())
