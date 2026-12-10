# TST-3: measurements on QEMU/KVM (2026-12-02)

**The setup.**
- QNX 8.0 x86_64 in QEMU/KVM (`-enable-kvm -cpu host`, 2 vCPUs, Intel i3-4010U host), platform
  profile `kvm`, v2 active, nothing pinned.
- Two runs of the same build, back to back:
  - **with secpol**: the official image since 02/12 (`--secpol=open`, `canary_ai_t` restricted,
    ISO-3). The main numbers below come from this run;
  - **without secpol**: the image before 02/12, kept for comparison.
- This is a VM on a modest CPU. Read the values as relative magnitudes and margins, not as
  hardware figures.

**Collection.**
- `target/scripts/tst3_collect.sh <dir> 300 10 6`: 300 s at rest, then 10 `hang` faults of
  v2, 6 s apart.
- `canary_stat` was saved after each phase, and the whole black box ring copied at the end.
- `host/tst3_stats.py ring.bin` processed the last supervisor run (≈ 36,000 tick records).

**Raw data.**
- With secpol: `runs_2026-12-02_tst3_secpol/`.
- Without secpol: `runs_2026-12-02_tst3/`. Both hold `status_rest.txt`, `status_faults.txt` and
  `tst3_stats.txt`.

**The SUP-2 change.** Since `77cf16e`, the 10 ms loop no longer sends to the AI itself:
- a caller thread does the `MsgSend`;
- the loop waits for its result up to its own deadline.

So "supervisor → ctrl_ai round trip" is the loop's wait for the caller's result. The "without
secpol" run predates that change: there, it is the loop's own `MsgSend`.

## At rest: 300 s, 30,004 ticks

| Measure | p50 | p99 | p99.9 | max | without secpol: p50 / p99 / max |
| --- | --- | --- | --- | --- | --- |
| supervisor → ctrl_ai round trip (incl. inference) | 34 µs | 207 µs | 260 µs | 1076 µs | 40 / 218 / 583 µs |
| time inside ctrl_ai (receive → reply) | 15 µs | 51 µs | 90 µs | 236 µs | 16 / 57 / 280 µs |
| tick wake-up latency (timer pulse → supervisor running) | 149 µs | 303 µs | 502 µs | 2048 µs | 193 / 366 / 1993 µs |
| period between consecutive tick records (nominal 10,000 µs) | 10,000 µs | 10,311 µs | 10,494 µs | 11,970 µs | 10,000 / 10,343 / 11,739 µs |

**The supervisor's own counters at rest** (with secpol, then without):

| Counter | With secpol | Without secpol |
| --- | --- | --- |
| period mean | 10,000.0 µs | 10,000.0 µs |
| period min / max | 8,113 / 12,047 µs | 7,970 / 11,835 µs |
| overruns | 0 | 0 |
| longest loop | 1,266 µs | 839 µs |
| maximum round trip: ctrl_safe | 434 µs | 436 µs |
| maximum round trip: ctrl_ai | 1,076 µs | 583 µs |
| maximum round trip: actuator | 590 µs | 481 µs |
| deadline misses (safe / ai / act) | 0 / 0 / 0 | 0 / 0 / 0 |
| platform faults | 0 | 0 |

**At rest, secpol changes nothing that matters.**
- Medians and p99s are the same or slightly better.
- A single maximum is higher: one AI round trip of 1.08 ms. Its deadline is 3 ms.
- The 2,048 µs maximum wake-up latency is below the kvm profile's 2,699 µs threshold.

## Fault → switch: 10 × `hang` of the active model (with secpol)

| Fault | Timed-out request (D_ai = 3000 µs) | Kill requested | HAM restart | Back to the AI |
| --- | --- | --- | --- | --- |
| 1 | 4010 µs | +9 ticks | +11 | +120 |
| 2 | 4008 µs | +9 | +11 | +120 |
| 3 | 3880 µs | +9 | +11 | +120 |
| 4 | 3964 µs | +9 | +10 | +120 |
| 5 | 3956 µs | +9 | +11 | +120 |
| 6 | 3884 µs | +9 | +10 | +120 |
| 7 | 3939 µs | +9 | +11 | +120 |
| 8 | 3872 µs | +9 | +11 | +120 |
| 9 | 3915 µs | +9 | +11 | +120 |
| 10 | 3942 µs | +9 | +11 | +120 |

Without secpol: 3829–3986 µs, kill at +9, HAM restart at +10–11, back at +120–121. The same.

**Detection, then switch, in the same tick.**
- The timed-out wait ranges over 3872–4010 µs (median 3940 µs).
- In that same tick, the supervisor commands with `u_safe`.
- For the full chain inside the tick, see the kernel trace: tick → `u_safe` to the actuator in
  3.89 ms (`2026-12-02_qnx1_hang_trace.md`).
- The ~0.9 ms over D_ai is the expiry being processed on the next clock interrupt.

**Recovery.**
- The kill is requested after the 10th blamed V1 (+9 ticks), and HAM restarts the instance
  (+10–11).
- The supervisor returns to the AI after the 100-tick hysteresis, at +120 ticks (≈ 1.2 s).

**Over the whole fault phase:**
- 0 ctrl_safe misses, 0 actuator misses;
- `ai_caller_busy` 0;
- the plant reached no limit (`flags=OK`).

### The one difference: late ticks around the HAM restarts (secpol open mode)

| Over the fault phase | With secpol | Without secpol |
| --- | --- | --- |
| platform faults (late wake > 2699 µs) | **15** | 0 |
| period overruns | **6** | 0 |
| longest period | **19.8 ms** | 12.3 ms |
| max wake-up latency | **9.8 ms** | 2.4 ms |

**When they happen.** Every one of the 15 late ticks is tied to a restart:
- 3 at +11 ticks after a switch: the HAM restart, a spawn;
- 12 at +57 to +63 ticks: about 0.5 s after the restart, while the new instance starts up and
  runs its isolation checks.

**Cause.** This is the cost of secpolgenerate's observation in open mode, measured in
`2026-12-02_secpol_open_jitter.md`: late ticks within ~0.6 s of a process start, and none when
secpolgenerate cannot see the kernel trace.

**How the system handled them.**
- The supervisor counted them as platform faults. It blamed no model for them: the 207 blamed
  V1 are the hung model's own timeouts, about 20 per fault.
- ctrl_safe was in command during all of them.
- The production path is a compiled policy in secure mode, with no secpolgenerate (ISO-4, P2).

## Black box overhead

The supervisor measures each tick's `bb_put`: one SHA-256 over 224 bytes, plus a 256-byte
copy into the shm ring.

| | With secpol | Without secpol |
| --- | --- | --- |
| mean | **12.5 µs (0.13 % of the 10 ms period)** at rest, 12.4 µs over the whole run | 18.4 µs (0.18 %) at rest, 17.8 µs over the whole run |
| max | 343 µs | 384 µs |
| eval events dropped | 0 | 0 |
