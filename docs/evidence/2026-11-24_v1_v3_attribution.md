# 2026-11-24 - V1 blamed by the supervisor's own lateness, relative V3

QNX 8.0 on QEMU x86_64, 2 vCPUs, **TCG** (no `-accel`; the host is an Apple M2 Pro, arm64, and HVF cannot accelerate an x86_64 guest). Commits `36e026e` (V3) and `12e8ae2` (V1).

## V1: platform faults

### Rule

Every tick, the supervisor measures how late it woke up. If it woke up more than `timing.platform_late_us` (2000 µs) late, or if the AI deadline fired that late (the call's measured time was more than D_ai + 2 ms), the tick is a **platform fault**:

- Authority is decided as usual: an AI that did not answer does not command.
- Nothing is blamed in that tick.

Otherwise, a timeout is blamed at once (`v1_blame_ticks` = 1; the consecutive-ticks count stays available as a fallback). The shadow's live check inherits the flag of the tick it judges, plus its own late-deadline test.

### Measuring lateness on QNX: three attempts

1. **`timer_gettime()` after the pulse** (`period - time left`). Useless: the time left has the 1 ms `ClockPeriod` granularity, so lateness came out as exactly 0, 2000 or 3000 µs.
2. **Absolute schedule.** The timer is armed with `TIMER_ABSTIME | TIMER_PRECISE` and a ms-aligned t0, and lateness is `(wake - t0) mod period`. Correct for ~20 s, but after a long stall (41 ms) the periodic timer kept a later phase: 5 minutes in, 82 % of the ticks looked more than 5 ms late.
3. **Against the timer's own phase** (`rt_late_update()`, `target/lib/rt.c`, O(1) per tick). The reference is the best wake-up of the previous 100 ticks, and an earlier wake-up moves it at once. A constant offset is not counted; jitter and stalls are. This is the one in use.

### Numbers

**Bare timer**, Canary stopped (`timerlat -n 20`: a 10 ms pulse timer at prio 55, same setup):

| Measure | Absolute schedule (attempt 2) | Own phase (attempt 3) |
| --- | --- | --- |
| mean lateness per 1 s block | 1.88–2.24 ms (stable, no drift in 20 s) | 1.58–2.00 ms |
| max | 4.8 ms | 3.7 ms |
| ticks > 2 ms | 53.0 % | 46.5 % |

**Full system at rest**, v2 active, 5 minutes, 30 004 ticks, attempt 3:

| Measure | Value |
| --- | --- |
| lateness histogram | < 0.25 ms 1175, < 0.5 2129, < 1 7168, < 2 15275, < 5 4051, ≥ 5 206 |
| platform faults (> 2 ms) | 4258 ticks = 14.2 %, **≈ 850 per minute** |
| ... of which late deadline | 1 |
| ticks > 5 ms | 206 = 0.7 %, ≈ 41 per minute |
| max lateness | 22.7 ms |
| AI deadline misses | 1 in 5 min, classified as a platform fault (its deadline fired late): **guilty (a) = 0** |
| supervisor period | mean 10003.7 µs, max 32.7 ms, 13 overruns |

There is less jitter with the system running than with the bare timer (14 % vs 46 % of ticks over 2 ms). In TCG an idle vCPU takes longer to wake up.

**Reading.** The 2000 µs threshold suppresses blame in about one tick out of seven at rest under QEMU. A real hang is still blamed: its timeouts repeat every tick, so the first on-time tick blames it (86 % chance on each tick). A 5000 µs threshold would flag only the real stalls (≈ 41 per minute). It is a single parameter. On real hardware the expected lateness is below the 1 ms clock tick, so 2000 µs would almost never trigger.

### A side effect found by the tests: cold start

With V1 blamed at once, v2 was rejected in its **first** live check: a freshly spawned instance answers its first request late (cold start, HAM attach in the serving thread). `model_mgr` now warms each instance up before the shadow starts, and the deploy fails with ETIMEDOUT if it never succeeds:

- it sends TWIN requests until 5 consecutive replies arrive within D_ai, for at most 2 s;
- in the logs, v2 needed 6 requests (the first was late) and v4 needed 5.

### Target runs with the final binaries (`12e8ae2`)

| Test | Result |
| --- | --- |
| `DEPLOY=1 test_sup56.sh` | 3 runs in a row, 17/17 PASS each. v4 in shadow + 22 N was rejected by (c) in all three; v4 on probation + 16 N was rolled back by (b) in all three (SAFE one tick before the excursion) |
| `test_sup2_hang.sh` | hang → `SAFE test V1, guilty (a)` in the same tick (blamed at once now) |
| `test_ham1.sh` | PASS |
| `test_sup8_ham2.sh` | PASS |

## V3: relative to the LQR's own jump

The rule:

- Authority is unchanged: if `|u_ai - u_prev| > du_max` (4 N), `ctrl_safe` commands that tick.
- Blame: if `|u_ai - u_prev| > |u_safe - u_safe_prev| + v3_margin_n` (4 N).
- This replaces the binary exemption ("no blame if u_safe jumped too").

Host test (`tests/host/test_rules.c`), closed loop on the nominal plant with the 16 N demo kick: a model that bangs between −u_max and +u_max during the kick (20 N jumps) is **guilty by V3 in 7 of the kick ticks**, while the LQR in the same loop is blamed in **0**. Unit cases:

- a 5 N jump with the LQR steady: guilty;
- a 5 N jump with the LQR jumping 4.5 N: not blamed;
- a 20 N jump with the LQR jumping 3.5 N: guilty.

On the target, v2 was not blamed by V3 during any kick in the three runs: the false rollback from the previous rule did not come back.

## Open point: one V1 blame that is not explained

In run 1 of the three `test_sup56.sh` runs, v2 (active, STABLE) missed one deadline while v4 was being deployed (tick 5178). That tick was not a platform fault: the supervisor woke up on time and the deadline did not fire late. So it was blamed: `SAFE v2 V1, guilty (a)`. There was no rollback, because v2 was STABLE; on probation it would have been a false rollback.

Runs 2 and 3, and the 5 minutes at rest, had no such case. The likely cause is contention at deploy time:

- `model_mgr` (prio 30) validates the file and warms v4 up;
- the eval thread starts its live checks;
- v2 and v4 are both FIFO 20.

This is not confirmed. The SAFE log line now carries the AI RTT and the tick's lateness (after `12e8ae2`) to diagnose the next case. Possible mitigations: let the warm-up use a lower-priority path, or keep `v1_blame_ticks` = 2 as a fallback.


## V1 investigation: does a new instance's start-up steal CPU? (2026-11-24, night)

- **Hypothesis (human):** the deploy starts the new instance at prio 20, the same as the active model, and its initialization takes CPU from v2.
- **Change (`5c5b98f`):** `model_mgr` spawns a new `ctrl_ai` at `prio.ctrl_ai_load` = 15 and warms it up at 15. Just before `SET_SHADOW`, it raises every thread to 20 with `SchedSet()`. Checked with `pidin`: prio 20 after the raise. A reused instance is not touched.
- **Before the change:** the unexplained case did not happen during a spawn. In that run the v4 deploy *reused* the instance started 40 s earlier; the miss came 1.01 s into the shadow, on the tick a twin rollout started.

20 runs of `DEPLOY=1 test_sup56.sh` with the change:

| Batch | Result | V1 blamed on a STABLE model during a deploy | V1 blamed elsewhere |
| --- | --- | --- | --- |
| 1 (`5c5b98f`, old logging) | 8 × 17/17, 1 × 16/17, 1 × 10/17 | 0 | **1: v2 on probation, rolled back by (a) V1** at tick 3100, 65 ticks (0.65 s) after its promotion. No deploy and no shadow were running; v2 was still in SAFE, recovering. RTT and lateness are not known: that path did not log them, and the per-tick platform-fault lines (~850/min) had overwritten the slog2 buffer |
| 2 (`932c184`, new logging) | 10 × 17/17 | 0 | 0 |

The other non-17/17 run in batch 1 was v4 rolled back by (a) V3 instead of (b)/(c). It was a correct blame on the bad model; the test now accepts (a), (b) or (c).

**Conclusion.** No V1 was seen on a STABLE model during a deploy in 20 runs, but the one false rollback happened with no deploy at all. So the spawn hypothesis does not explain it, and no rule was changed. Every blamed V1 is now logged, in any mode, with errno, AI RTT, tick lateness, mode/probation and whether the eval thread was running twin work. Platform faults are summarized once per second, and the slog2 buffer is 16 pages. The next occurrence will carry the data.

**Over all 35 runs since the V1 change: 2 unexplained V1 blames on a good model, 1 of them a false rollback (about 3 %).**

**How v4 was blamed in those 20 runs:**

- on probation with 16 N: (c) 11, (b) 8, (a) V3 1;
- in shadow with 22 N: (c) 20/20.
