# TST-3: measurements on QEMU/KVM (2026-12-02)

Platform: QNX 8.0 x86_64 in QEMU/KVM (`-enable-kvm -cpu host`, 2 vCPUs, Intel i3-4010U host),
platform profile `kvm`, v2 active, nothing pinned. This is a VM on a modest CPU, so read the
values as relative magnitudes and margins, not as hardware figures.

**Collection.**
- `target/scripts/tst3_collect.sh /data/canary/log/tst3 300 10 6`: 300 s at rest, then 10
  `hang` faults of v2, 6 s apart.
- `canary_stat` was saved after each phase, and the whole black box ring copied at the end.
- `host/tst3_stats.py ring.bin` processed the last supervisor run (36,018 tick records).
- Raw data: `runs_2026-12-02_tst3/` (`status_rest.txt`, `status_faults.txt`,
  `tst3_stats.txt`).

## At rest: 300 s, 30,004 ticks

| Measure | p50 | p99 | p99.9 | max |
| --- | --- | --- | --- | --- |
| supervisor → ctrl_ai round trip (`MsgSend`, incl. inference) | 40 µs | 218 µs | 291 µs | 583 µs |
| time inside ctrl_ai (receive → reply) | 16 µs | 57 µs | 100 µs | 280 µs |
| tick wake-up latency (timer pulse → supervisor running) | 193 µs | 366 µs | 1118 µs | 1993 µs |
| period between consecutive tick records (nominal 10,000 µs) | 10,000 µs | 10,343 µs | 10,497 µs | 11,739 µs |

The supervisor's own counters (`status_rest.txt`):
- period mean 10,000.0 µs, min 7,970 µs, max 11,835 µs, 0 overruns;
- longest loop 839 µs;
- maximum round trips: ctrl_safe 436 µs, ctrl_ai 583 µs, actuator 481 µs;
- deadline misses: safe 0, ai 0, act 0.

The 1,993 µs maximum wake-up latency is below the kvm profile's 2,699 µs platform threshold.

## Fault → switch: 10 × `hang` of the active model

| Fault | Timed-out `MsgSend` (D_ai = 3000 µs) | Kill requested | HAM restart | RECOVER → AI |
| --- | --- | --- | --- | --- |
| 1 | 3940 µs | +9 ticks | +11 | +121 |
| 2 | 3915 µs | +9 | +11 | +120 |
| 3 | 3882 µs | +9 | +11 | +120 |
| 4 | 3911 µs | +9 | +11 | +121 |
| 5 | 3829 µs | +9 | +11 | +120 |
| 6 | 3936 µs | +9 | +10 | +120 |
| 7 | 3919 µs | +9 | +11 | +120 |
| 8 | 3986 µs | +9 | +11 | +120 |
| 9 | 3943 µs | +9 | +10 | +120 |
| 10 | 3974 µs | +9 | +11 | +121 |

**Detection, then switch, in the same tick.** The timed-out round trip ranges over
3829–3986 µs (median 3928 µs). In that same tick the supervisor commands with `u_safe`.
- For the full chain inside the tick, see the kernel trace: tick → `u_safe` to the actuator
  in 3.89 ms (`2026-12-02_qnx1_hang_trace.md`).
- The 0.83–0.99 ms over D_ai is the expiry being processed on the next clock interrupt (same
  note).

**Recovery.**
- The kill is requested after the 10th blamed V1 (+9 ticks) and HAM restarts the instance
  (+10–11).
- The supervisor returns to the AI after the 100-tick hysteresis, at +120–121 ticks
  (≈ 1.2 s).
- Over the whole fault phase: 0 ctrl_safe misses, 0 actuator misses, 0 overruns. The longest
  loop was 4,211 µs and the longest period 12,312 µs. The plant reached no limit
  (`flags=OK`).

## Black box overhead

The supervisor measures each tick's `bb_put` (one SHA-256 over 224 bytes plus a 256-byte
copy into the shm ring):
- **mean 18.4 µs (0.18 % of the 10 ms period)** at rest and 17.8 µs over the whole run;
- **max 384 µs** over this supervisor run's ~36,000 records (74,613 is the ring's total
  across runs);
- 0 eval events dropped.
