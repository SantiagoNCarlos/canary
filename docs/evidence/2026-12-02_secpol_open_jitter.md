# secpol "open" mode: secpolgenerate's observation delays ticks around process starts (KVM, 2026-12-02)

**Question:** on the secpol image, a few ticks wake up late, by up to ~11 ms, and the supervisor
counts them as platform faults. They were first seen in the ISO-3 regression
(`2026-12-02_iso3_secpol.md`). Does secpolgenerate's learning (`--secpol=open`) cause them?

**Answer: yes. It is a cost of the development mode.**
- When secpolgenerate is kept from seeing the kernel trace, the same workload gives no late
  tick at all.
- The late ticks appear only shortly after a process start or a model spawn:
  - within 0.4 s in the demo recordings;
  - up to 0.6 s after a HAM restart in TST-3 (`2026-12-02_tst3_kvm_numbers.md`).
- In production the policy is compiled and loaded in `--secpol=secure` mode, where
  secpolgenerate does not run. That image was not built (ISO-4, P2, in [REQUIREMENTS.md](../REQUIREMENTS.md)).

## Why a kernel trace cannot show it (observer effect)

`trace_spawn.sh` traces Canary's start-up and a deploy with `tracelogger -w`. In those traced
runs:
- **no tick was late;**
- **secpolgenerate logged nothing.**

Every `ctrl_ai` start normally makes it log a refused `setuid:0`: ctrl_ai's own check that root
cannot come back (ISO-3). During the 19:05:41–49 trace, none appeared. They appeared again at
19:05:50, after tracelogger stopped.

The reason:
- secpolgenerate learns from the instrumented kernel's trace events (two of its threads sit in
  `TRACEBUFFER`);
- while tracelogger holds the trace, secpolgenerate is blind.

So the trace cannot capture the stall. What it does give is a clean experiment: the same
workload with secpolgenerate seeing the events, and with it blind.

## A/B experiment (`target/scripts/spawn_jitter.sh`)

**One cycle:**
- start Canary (v2 active);
- deploy v3 3 s later (model_mgr spawns a `canary_ai_t` instance);
- 3 s later, read the supervisor's platform faults and wake-up lateness;
- stop.

**Modes:**
- `plain`: nothing else runs;
- `traced`: tracelogger holds the kernel trace for the whole cycle. Each cycle checks whether
  secpolgenerate logged the spawns.

| Mode (2 × 8 cycles each) | cycles seen by secpolgenerate | platform faults | ticks ≥ 2 ms | worst wake-up lateness |
| --- | --- | --- | --- | --- |
| `traced` (secpolgenerate blind) | 0 / 16 | **0** | **0** | 1.3 ms |
| `plain` (secpolgenerate sees the trace) | 16 / 16 | **9** | **10** | **10.8 ms** |

Raw data: `runs_2026-12-02_secpol_jitter/spawn_jitter_{1,2}.txt`.

**Reading the result.**
- The two modes run the same processes. The only difference is whether secpolgenerate
  processes the kernel's events. And tracing makes the kernel do *more* work, yet the traced
  mode is the clean one.
- Compared with the image without secpol, the same build and tests gave 0 platform faults
  (`2026-12-02_iso2_client_check.md`).
- At rest nothing changes: `rest_pf.sh 60` gave 0 faults and a 614 µs max, and `timerlat` showed
  no tick ≥ 1 ms (`2026-12-02_iso3_secpol.md`).

**What was not separated** (no tool can see it without blinding secpolgenerate):
- the cost of secpolgenerate consuming the trace;
- the cost of it updating the in-kernel policy;
- the cost of it handling the refused checks of the restricted `canary_ai_t`.

All three are part of open mode, and none exists in secure mode.

**It is not a one-time warm-up.**
- The late ticks keep appearing in about half the cycles, even after secpolgenerate has seen the
  same spawns dozens of times.
- Rules already learned do not make them go away.

## Effect on the demo (`rec_demo.sh`)

Six recordings: three plain and three with `--warmup` (one full unrecorded lifecycle first).
Every late tick was located in the recorded telemetry (`pf` counter, per tick):

| Run | late ticks at | v3 spawn | v4 spawn | kick | rollback |
| --- | --- | --- | --- | --- | --- |
| no warm-up 1 | 1578 | 326 | 1548 | 2864 | 2878 |
| no warm-up 2 | start, 336, 1550 | 326 | 1554 | 2866 | 2882 |
| no warm-up 3 | 352 | 326 | 1550 | 2862 | 2876 |
| warm-up 1 | none | 327 | 1551 | 2865 | 2881 |
| warm-up 2 | start, 1553 | 327 | 1551 | 2866 | 2881 |
| warm-up 3 | 366 | 326 | 1548 | 2860 | 2875 |

**Every late tick is within ~40 ticks (≤ 0.4 s) of a spawn or of the start-up.** None is near the
kick → rollback window, which comes more than 12 s later.
- All six runs: v4 rolled back by rule (c), dashboard events 9/9, 0 V1 blamed.
- **`--warmup` does not help:** 5 late ticks without it, 4 with it.

The option stays in `rec_demo.sh`, as decided, with this result documented. What keeps the demo
clean is how it is laid out: the spawns happen seconds before the kick.

Raw data: `runs_2026-12-02_secpol_jitter/rec_demo_{no_warmup,warmup}.txt`.

## How the system treats it

**Correctly.**
- A late wake-up above the platform profile's threshold (kvm: 2699 µs) is counted as a
  **platform fault** and is not blamed on a model.
- Over all the runs above:
  - 0 V1 blamed;
  - 0 AI timeouts;
  - the plant reached no limit;
  - the rollback decision never changed.
