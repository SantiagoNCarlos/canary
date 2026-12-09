#!/usr/bin/env python3
"""tst3_stats.py - TST-3 numbers from a copy of the black box ring.

Only the last supervisor run counts: the records after the newest START record.

Reads ring.bin (a copy of /dev/shmem/canary_bb taken by
target/scripts/tst3_collect.sh: a 72-byte ring header, then n 256-byte records,
record seq at slot seq % n; layout in common/canary_bb.h) and prints:
  - at rest (the tick records before the first SAFE event): the supervisor ->
    ctrl_ai round trip (ai_rtt_us), the time inside ctrl_ai (ai_service_us),
    the wake-up latency of the 10 ms tick (wake_late_us) and the period between
    consecutive tick records, as p50 / p99 / p99.9 / max;
  - for every hang fault: the round trip of the timed-out request in the tick
    that switched to ctrl_safe, and how many ticks until model_mgr's kill
    request, HAM's restart and the return to the AI.

Usage: host/tst3_stats.py ring.bin

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
import struct
import sys

sys.path.insert(0, __file__.rsplit("/", 1)[0])
import bbverify as bb  # noqa: E402  (record layout and event names)

RING_HDR = struct.Struct("<IIIIQ32s16s")  # magic version rec_size n head genesis reserved: 72 bytes
RING_MAGIC = 0x31424243
SEQ_INVALID = 2**64 - 1
V1 = 0x1


def pct(vals, p):
    s = sorted(vals)
    if not s:
        return float("nan")
    k = max(0, min(len(s) - 1, int(round(p / 100.0 * len(s) + 0.5)) - 1))
    return s[k]


def row(name, vals, unit="us"):
    return (f"| {name} | {len(vals)} | {pct(vals, 50):.0f} | {pct(vals, 99):.0f} | {pct(vals, 99.9):.0f} | "
            f"{max(vals):.0f} | {unit} |")


def main():
    data = open(sys.argv[1], "rb").read()
    magic, _ver, rec_size, n, head, _g, _r = RING_HDR.unpack_from(data)
    if magic != RING_MAGIC or rec_size != bb.REC_SIZE:
        sys.exit("not a black box ring")
    recs = []
    for seq in range(max(0, head - n), head):
        off = RING_HDR.size + (seq % n) * rec_size
        r = bb.parse(data[off:off + rec_size])
        if r["seq"] == seq:
            recs.append(r)
    # the ring outlives the supervisor: keep only the last run (after its START record)
    last_start = max((i for i, r in enumerate(recs) if r["type"] == 3), default=0)
    recs = recs[last_start:]
    ticks = [r for r in recs if r["type"] == 1]
    events = [r for r in recs if r["type"] == 2]
    ev_name = lambda r: bb.EVENTS[r["ev"]["type"]] if r["ev"]["type"] < len(bb.EVENTS) else "?"
    first_safe = next((r["tick"] for r in events if ev_name(r) == "SAFE"), None)
    rest = [r for r in ticks if first_safe is None or r["tick"] < first_safe]
    print(f"ring: n={n} head={head}, {len(recs)} records ({len(ticks)} ticks, {len(events)} events); "
          f"rest: ticks {rest[0]['tick']}..{rest[-1]['tick']} ({len(rest)} ticks, "
          f"{(rest[-1]['t_ns'] - rest[0]['t_ns']) / 1e9:.1f} s)")

    rtt = [r["ai_rtt_us"] for r in rest if r["ai_service_us"] > 0]
    svc = [r["ai_service_us"] for r in rest if r["ai_service_us"] > 0]
    late = [r["wake_late_us"] for r in rest]
    period = [(b["t_ns"] - a["t_ns"]) / 1e3 for a, b in zip(rest, rest[1:]) if b["tick"] == a["tick"] + 1]
    print("\n| At rest (v2 active) | samples | p50 | p99 | p99.9 | max | unit |")
    print("| --- | --- | --- | --- | --- | --- | --- |")
    print(row("supervisor -> ctrl_ai round trip (MsgSend, ai_rtt_us)", rtt))
    print(row("time inside ctrl_ai (ai_service_us)", svc))
    print(row("tick wake-up latency (wake_late_us)", late))
    print(row("period between tick records", period))
    print(f"\nperiod deviation from 10000 us: max |dev| = {max(abs(p - 10000) for p in period):.0f} us")

    # faults: the first blamed V1 tick after a tick in AI mode
    print("\n| Fault | switch tick | timed-out round trip (us) | wake late (us) | kill requested (+ticks) "
          "| HAM restart (+ticks) | RECOVER event (+ticks) | back to the AI (+ticks) |")
    print("| --- | --- | --- | --- | --- | --- | --- | --- |")
    prev = None
    k = 0
    for r in ticks:
        if (r["guilty"] & V1) and prev is not None and prev["mode"] == 0 and (first_safe is None or r["tick"] >= first_safe):
            k += 1
            t = r["tick"]
            nxt = lambda name: next((e["tick"] - t for e in events if e["tick"] >= t and ev_name(e) == name), None)
            back = next((x["tick"] - t for x in ticks if x["tick"] > t and x["mode"] == 0), None)
            rec = nxt("RECOVER")
            print(f"| {k} | {t} | {r['ai_rtt_us']} | {r['wake_late_us']} | {nxt('HANG')} | {nxt('HAM')} | {rec} | {back} |")
        prev = r


if __name__ == "__main__":
    main()
