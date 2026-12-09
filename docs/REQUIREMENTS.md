# Requirements

This page lists every requirement in Canary, with its acceptance criterion, its status and where
to find the proof. Other documents use the IDs in parentheses, for example (SUP-2), to point
here.

- **Priority:**
  - **P0:** without it there is nothing to show.
  - **P1:** needed for a complete system.
  - **P2:** stretch work.
- **Status:**
  - **Done:** the acceptance criterion was checked on the target. The commit is the one that
    met it.
  - **Open:** the work exists, but the criterion is not fully met yet.
  - **Not built:** a P2 item we chose not to build.
- **Measurements:** all of them were taken under QEMU, as relative comparisons and margins; see
  [RESULTS.md](RESULTS.md).
- **Not tracked here:** the hackathon submission itself (the video and the Devpost form).

Status links open the commit on GitHub. Evidence links point to files under
[`docs/evidence/`](evidence/).

## Environment and build

| ID | Requirement | P | Acceptance | Status | Evidence |
| --- | --- | --- | --- | --- | --- |
| ENV-1 | Repository with the Apache-2.0 license | P0 | GitHub detects the license | Done, [`da26e43`][ENV-1] | [LICENSE](../LICENSE), [NOTICE](../NOTICE) |
| ENV-2 | Root Makefile: `make target` builds every QNX binary, `make deploy` copies them to the target, `make host` sets up Python | P0 | From a clean clone, `make target deploy` leaves the binaries on the target | Done, [`3dafbb1`][ENV-2] | [repro from scratch](evidence/2026-12-02_repro_from_scratch.md) |
| ENV-3 | Check the image: HAM, an unprivileged user, a persistent writable path, secpol, `tracelogger` | P0 | Findings recorded (below) | Done, [`3502105`][ENV-3] | [`envprobe.c`](../target/tools/envprobe.c) |
| ENV-4 | Image options and snippets to build an image with everything Canary needs, and start-up at boot | P1 | With `mkqnximage --build` and the snippets, the system boots ready | Done, [`92eb14f`][ENV-4] | [repro from scratch](evidence/2026-12-02_repro_from_scratch.md) |
| ENV-5 | `canary_start.sh` starts every process in order with its priority; `canary_stop.sh` stops them | P1 | One command starts the whole system | Done, [`791f34d`][ENV-5] | [`canary_start.sh`](../target/scripts/canary_start.sh) |
| ENV-6 | Non-interactive commands, each with a timeout: `check-target`, `deploy`, `start`, `stop`, `run`, `status`, `logs`, `demo` | P0 | Build, deploy, start, query and stop the system with no command left hanging | Done, [`86cc6eb`][ENV-6] | [`scripts/`](../scripts/), [BUILD.md](BUILD.md) |

**ENV-3 findings:**
- **HAM:** not in the default image. It ships with the SDP, and `make deploy` copies it to
  `/data/canary`.
- **Unprivileged users:** the image has `user1` to `user6`. Canary names uid 1001 `canary_ai`.
- **Persistent path:** `/data` is a qnx6 partition on the QEMU disk.
- **secpol:** available with `mkqnximage --secpol=open`, which Canary uses.
- **Tracing:** `tracelogger` and the instrumented kernel are in the image.
- **Timer:** `ClockPeriod()` is 1 ms.

[ENV-1]: https://github.com/SantiagoNCarlos/canary/commit/da26e43
[ENV-2]: https://github.com/SantiagoNCarlos/canary/commit/3dafbb1
[ENV-3]: https://github.com/SantiagoNCarlos/canary/commit/3502105
[ENV-4]: https://github.com/SantiagoNCarlos/canary/commit/92eb14f
[ENV-5]: https://github.com/SantiagoNCarlos/canary/commit/791f34d
[ENV-6]: https://github.com/SantiagoNCarlos/canary/commit/86cc6eb

## Simulated plant

| ID | Requirement | P | Acceptance | Status | Evidence |
| --- | --- | --- | --- | --- | --- |
| PLT-1 | `common/cartpole.c`: non-linear cart-pole dynamics with RK4, shared by `plant_sim` and the digital twin | P0 | A host test matches the Python model to < 1e-6 over 5 s | Done, [`e996a66`][PLT-1] | [`test_cartpole.py`](../tests/host/test_cartpole.py) |
| PLT-2 | `plant_sim`: 10 ms pulse timer, 10 RK4 substeps, zero-order hold, state in shared memory with a seqlock | P0 | With u = 0 and θ0 = 0.05, the pole falls as in Python | Done, [`6c410f9`][PLT-2] | [`check_plant_fall.py`](../tests/target/check_plant_fall.py) |
| PLT-3 | Stale command: no command for 30 ms means u = 0 and a `STALE` flag | P0 | Killing `actuator_drv` shows `STALE` in the status | Done, [`6c410f9`][PLT-3] | the commit |
| PLT-4 | Kicks: a force of N newtons for 100 ms through `/dev/canary/kick` | P1 | The kick shows in the telemetry | Done, [`1b308c7`][PLT-4] | [dashboard capture](evidence/dashboard/2026-12-02_sup7_counters.png) |
| PLT-5 | Physical limits: past \|x\| > 2.4 or \|θ\| > π/2 the plant is `CRASHED` and frozen until `reset=1` | P1 | The run without Canary shows `CRASHED`; a reset brings the plant back | Done, [`58cf317`][PLT-5] | [test run](evidence/runs_2026-12-02_audit/test_plt5_reset.txt), [without Canary](evidence/2026-12-02_host2_nocanary.md) |

[PLT-1]: https://github.com/SantiagoNCarlos/canary/commit/e996a66
[PLT-2]: https://github.com/SantiagoNCarlos/canary/commit/6c410f9
[PLT-3]: https://github.com/SantiagoNCarlos/canary/commit/6c410f9
[PLT-4]: https://github.com/SantiagoNCarlos/canary/commit/1b308c7
[PLT-5]: https://github.com/SantiagoNCarlos/canary/commit/58cf317

## Safe controller

| ID | Requirement | P | Acceptance | Status | Evidence |
| --- | --- | --- | --- | --- | --- |
| CTL-1 | `host/train/lqr.py` computes K and P (Riccati) into `params.json` | P0 | The LQR in Python balances from θ0 = 0.3 rad | Done, [`996ba5f`][CTL-1] | [`test_lqr.py`](../tests/host/test_lqr.py) |
| CTL-2 | `ctrl_safe`: server that answers u = −Kx, saturated, at priority 50 | P0 | `plant_sim` with `ctrl_safe` alone balances from θ0 = 0.3 and survives 5 N kicks | Done, [`6687416`][CTL-2] | the commit |

[CTL-1]: https://github.com/SantiagoNCarlos/canary/commit/996ba5f
[CTL-2]: https://github.com/SantiagoNCarlos/canary/commit/6687416

## Models and inference

| ID | Requirement | P | Acceptance | Status | Evidence |
| --- | --- | --- | --- | --- | --- |
| AI-1 | Behaviour cloning of the LQR into a 4-32-32-1 tanh MLP | P0 | The MLP balances from θ0 = 0.3 in Python | Done, [`f2ac8a0`][AI-1] | [`test_models.py`](../tests/host/test_models.py) |
| AI-2 | `.cnry` model format with CRC-32 | P0 | A host test round-trips a model exactly | Done, [`89af78c`][AI-2] | [`test_cnry.py`](../tests/host/test_cnry.py) |
| AI-3 | `ctrl_ai`: loads and checks a `.cnry`, runs inference in C with no allocation, serves `canary/ai/<version>` | P0 | Same output as Python (error < 1e-4) on 1000 random states | Done, [`8370412`][AI-3] | [`check_ai_inference.py`](../tests/target/check_ai_inference.py) |
| AI-4 | Demo models: v2 good, v3 biased, v4 trained for the wrong pendulum length | P0 | v2 passes the rollouts, v3 fails over 50 %, v4 passes small kicks and fails large ones, with a kick range where `ctrl_safe` recovers and v4 diverges | Done, [`2085da3`][AI-4] | [kick sweep](evidence/2026-11-23_ai4_kick_sweep.md) |
| AI-5 | Fault injection in `ctrl_ai`: `hang`, `nan`, `spike`, `crash`, `slow <ms>`, `open_actuator` | P1 | Each fault is triggered from `/dev/canary/fault` | Done, [`4081739`][AI-5] | [test run](evidence/runs_2026-12-02_audit/test_ai5_faults.txt) |

[AI-1]: https://github.com/SantiagoNCarlos/canary/commit/f2ac8a0
[AI-2]: https://github.com/SantiagoNCarlos/canary/commit/89af78c
[AI-3]: https://github.com/SantiagoNCarlos/canary/commit/8370412
[AI-4]: https://github.com/SantiagoNCarlos/canary/commit/2085da3
[AI-5]: https://github.com/SantiagoNCarlos/canary/commit/4081739

## Supervisor

| ID | Requirement | P | Acceptance | Status | Evidence |
| --- | --- | --- | --- | --- | --- |
| SUP-1 | Main loop at 100 Hz on a pulse timer, priority 55 | P0 | The status shows a steady 100 Hz and the worst case | Done, [`0538bb5`][SUP-1] | [tick numbers](evidence/2026-12-02_tst3_kvm_numbers.md) |
| SUP-2 | Calls to the model and to `ctrl_safe` with `TimerTimeout()` deadlines | P0 | With a `hang` fault, `ctrl_safe` commands in the same tick and the pendulum stays up | Done, [`471fc68`][SUP-2] | [hang](evidence/2026-11-23_sup2_hang.md), [caller thread](evidence/2026-12-02_sup2_ai_caller.md), [root cause](evidence/2026-12-02_tmo_root_cause.md) |
| SUP-3 | Checks V1–V4 with the LQR's P; rules (a), (b), (c) for authority and blame | P0 | `nan`, `spike` and a forced v3 are rejected and the plant stays up; a kick that leaves the envelope with v2 in command is not blamed on v2 | Done, [`07d3d4c`][SUP-3] | [faults](evidence/2026-11-23_sup3_sup4_faults.md), [rules](evidence/2026-11-24_sup3_sup5_sup6.md) |
| SUP-4 | Modes AI, SAFE and PROBATION, with recovery hysteresis | P0 | After a transient fault, control returns to the model only after the recovery time | Done, [`07d3d4c`][SUP-4] | [faults](evidence/2026-11-23_sup3_sup4_faults.md) |
| SUP-5 | Evaluation thread (priority 25) for the shadow model: live statistics and digital-twin rollouts | P0 | v2 in shadow is promoted; v3 is rejected with its reason; a kick during v2's shadow is not blamed on v2 | Done, [`50f14be`][SUP-5] | [shadow](evidence/2026-11-24_sup3_sup5_sup6.md) |
| SUP-6 | Atomic promotion, probation, and rollback to the previous model in the same tick | P0 | With v4 on probation and the demo kick, `ctrl_safe` takes over by the tick of the excursion, v4 is blamed by (b) or (c), v2 is back and the plant never falls; v2 on probation is not rolled back | Done, [`50f14be`][SUP-6] | [shadow](evidence/2026-11-24_sup3_sup5_sup6.md), [10 runs](evidence/2026-12-01_load_v3.md) |
| SUP-7 | Metrics in shared memory: ticks, missed deadlines, switches, detection-to-switch time, IPC RTT percentiles, shadow score | P1 | Shown in `/dev/canary/status` and on the dashboard | Done, [`39bd149`][SUP-7] | [dashboard capture](evidence/dashboard/2026-12-02_sup7_counters.png) |
| SUP-8 | Reconnection after a model instance restarts | P1 | After a `crash` and a HAM restart, the model is evaluated again | Done, [`1b1c025`][SUP-8] | [reconnect](evidence/2026-11-24_sup8_ham2.md) |
| SUP-9 | Disturbance detector from the one-step prediction residual | P2 | | Not built | |

[SUP-1]: https://github.com/SantiagoNCarlos/canary/commit/0538bb5
[SUP-2]: https://github.com/SantiagoNCarlos/canary/commit/471fc68
[SUP-3]: https://github.com/SantiagoNCarlos/canary/commit/07d3d4c
[SUP-4]: https://github.com/SantiagoNCarlos/canary/commit/07d3d4c
[SUP-5]: https://github.com/SantiagoNCarlos/canary/commit/50f14be
[SUP-6]: https://github.com/SantiagoNCarlos/canary/commit/50f14be
[SUP-7]: https://github.com/SantiagoNCarlos/canary/commit/39bd149
[SUP-8]: https://github.com/SantiagoNCarlos/canary/commit/1b1c025

## Model manager and `/dev/canary`

| ID | Requirement | P | Acceptance | Status | Evidence |
| --- | --- | --- | --- | --- | --- |
| MM-1 | Resource manager `/dev/canary/{status,deploy,rollback,fault,kick,config}` | P0 | `cat` and `echo` work from the QNX shell | Done, [`64ea523`][MM-1] | [BUILD.md](BUILD.md) |
| MM-2 | Deploy: check the `.cnry`, spawn `ctrl_ai` with its priority, uid and limits, tell the supervisor | P0 | `echo .../v3.cnry > /dev/canary/deploy` puts v3 in shadow | Done, [`64ea523`][MM-2] | [`test_sup56.sh`](../target/scripts/test_sup56.sh) |
| MM-3 | At most three instances (active, shadow, standby); the rest are stopped cleanly | P1 | No orphan processes after several deploys | Done, [`fae3439`][MM-3] | [`test_mm3.sh`](../target/scripts/test_mm3.sh) |

[MM-1]: https://github.com/SantiagoNCarlos/canary/commit/64ea523
[MM-2]: https://github.com/SantiagoNCarlos/canary/commit/64ea523
[MM-3]: https://github.com/SantiagoNCarlos/canary/commit/fae3439

## Isolation

| ID | Requirement | P | Acceptance | Status | Evidence |
| --- | --- | --- | --- | --- | --- |
| ISO-1 | `ctrl_ai` runs unprivileged, with resource limits and its abilities locked | P0 | `pidin` shows the right uid and priority; `test_iso1.sh` passes | Done, [`7fa68b7`][ISO-1] | [test run](evidence/runs_2026-12-02_iso3/test_iso1.txt) |
| ISO-2 | Each server checks its client with the kernel's information and refuses everyone else | P1 | The `open_actuator` fault is denied (`EPERM`) and logged | Done, [`587d655`][ISO-2] | [client check](evidence/2026-12-02_iso2_client_check.md) |
| ISO-3 | secpol policy: the model may only connect to its own channel | P1 | The policy compiles and loads; a forbidden connection is refused and logged | Done, [`00f8ff8`][ISO-3] | [secpol](evidence/2026-12-02_iso3_secpol.md), [open-mode cost](evidence/2026-12-02_secpol_open_jitter.md) |
| ISO-4 | Production image with `--secpol=secure` and a full compiled policy | P2 | | Not built | |

[ISO-1]: https://github.com/SantiagoNCarlos/canary/commit/7fa68b7
[ISO-2]: https://github.com/SantiagoNCarlos/canary/commit/587d655
[ISO-3]: https://github.com/SantiagoNCarlos/canary/commit/00f8ff8

## High Availability Manager

| ID | Requirement | P | Acceptance | Status | Evidence |
| --- | --- | --- | --- | --- | --- |
| HAM-1 | HAM restarts a model instance that dies or hangs | P1 | With `crash` or `hang`, HAM restarts the instance and logs it | Done, [`94da1da`][HAM-1] | [HAM](evidence/2026-11-23_ham1.md), [from outside](evidence/2026-11-25_ham_external.md) |
| HAM-2 | HAM notifies the supervisor with a pulse | P1 | The event is in the black box | Done, [`c774c02`][HAM-2] | [notification](evidence/2026-11-24_sup8_ham2.md) |

[HAM-1]: https://github.com/SantiagoNCarlos/canary/commit/94da1da
[HAM-2]: https://github.com/SantiagoNCarlos/canary/commit/c774c02

## QNX depth

| ID | Requirement | P | Acceptance | Status | Evidence |
| --- | --- | --- | --- | --- | --- |
| QNX-1 | Kernel trace of a switch (`hang` → `ctrl_safe`) with `tracelogger`, opened in the System Profiler | P1 | Screenshot and `.kev` file in the evidence, explained in ARCHITECTURE.md | Open: trace captured and explained, the System Profiler screenshot is pending | [trace](evidence/2026-12-02_qnx1_hang_trace.md), [ARCHITECTURE.md](ARCHITECTURE.md#reading-a-switch-in-the-kernel-trace) |
| QNX-2 | "QNX features used" table in the README | P1 | Every row points to real code and to a step of the demo | Done, [`7956c90`][QNX-2] | [README](../README.md), [BUILD.md](BUILD.md) |
| QNX-3 | The priority inheritance trap: `ctrl_ai`'s channel uses `_NTO_CHF_FIXED_PRIORITY` | P1 | A measurement shows deadlines lost without the flag and kept with it; explained in ARCHITECTURE.md | Done, [`7956c90`][QNX-3] | [measurement](evidence/2026-12-02_qnx3_priority_inheritance.md), [ARCHITECTURE.md](ARCHITECTURE.md#deadlines-against-an-untrusted-server) |

[QNX-2]: https://github.com/SantiagoNCarlos/canary/commit/7956c90
[QNX-3]: https://github.com/SantiagoNCarlos/canary/commit/7956c90

## Actuator and hardware

| ID | Requirement | P | Acceptance | Status | Evidence |
| --- | --- | --- | --- | --- | --- |
| ACT-1 | `actuator_drv` in loopback mode: passes the applied force to `plant_sim` | P0 | The whole system runs with no board | Done, [`5251f8c`][ACT-1] | the commit |
| ACT-2 | Serial mode of `actuator_drv` towards an STM32 Nucleo | P2 | | Not built | |
| FW-0 | Choose the Nucleo, the display and the firmware toolchain | P2 | | Not built | |
| FW-1 | Nucleo firmware: frame parser and hardware watchdog | P2 | | Not built | |
| FW-2 | Status display on the Nucleo | P2 | | Not built | |
| FW-3 | Wireless kick button | P2 | | Not built | |

[ACT-1]: https://github.com/SantiagoNCarlos/canary/commit/5251f8c

## Black box

| ID | Requirement | P | Acceptance | Status | Evidence |
| --- | --- | --- | --- | --- | --- |
| BB-1 | Ring in shared memory, written by the supervisor, with a SHA-256 hash chain | P1 | Cost per tick measured and under 5 % of the period | Done, [`5815414`][BB-1] | [black box](evidence/2026-11-25_blackbox.md) |
| BB-2 | `blackbox` process: dumps per event and periodic, survives a `kill -9` of the supervisor | P1 | After killing the supervisor, the dump has the last records | Done, [`c774c02`][BB-2] | [black box](evidence/2026-11-25_blackbox.md), [anchors and permissions](evidence/2026-11-25_bb_anchors_perms.md) |
| BB-3 | `host/bbverify.py`: checks the chain, finds tampering, plots | P1 | One changed byte is reported at its exact record | Done, [`cfe6cb0`][BB-3] | [`test_bb.py`](../tests/host/test_bb.py), [tampered dump](evidence/runs_2026-12-02_audit/bbverify_1_tampered.txt) |

[BB-1]: https://github.com/SantiagoNCarlos/canary/commit/5815414
[BB-2]: https://github.com/SantiagoNCarlos/canary/commit/c774c02
[BB-3]: https://github.com/SantiagoNCarlos/canary/commit/cfe6cb0

## Telemetry and dashboard

| ID | Requirement | P | Acceptance | Status | Evidence |
| --- | --- | --- | --- | --- | --- |
| TEL-1 | `telemetry`: UDP at 50 Hz with state, mode, versions and metrics | P0 | A listener on the host receives the data | Done, [`bf0dc23`][TEL-1] | [recorded telemetry](evidence/2026-11-25_telemetry_demo.log) |
| HOST-1 | Dashboard: cart-pole animation, mode timeline, the four forces, shadow score and counters | P0 | A 10 s clip is clear with no explanation | Open: built and used for the demo GIF, final review pending | [dashboard captures](evidence/dashboard/), [demo GIF](media/dashboard_demo.gif) |
| HOST-2 | "Without Canary" mode: the bad model wired straight to the actuator, the plant falls | P1 | A flag or script reproduces it | Done, [`791f34d`][HOST-2] | [without Canary](evidence/2026-12-02_host2_nocanary.md) |

[TEL-1]: https://github.com/SantiagoNCarlos/canary/commit/bf0dc23
[HOST-2]: https://github.com/SantiagoNCarlos/canary/commit/791f34d

## Tests and measurements

| ID | Requirement | P | Acceptance | Status | Evidence |
| --- | --- | --- | --- | --- | --- |
| TST-1 | Host tests: dynamics (C against Python), CRC, SHA-256, `.cnry` and inference | P0 | `make test` passes | Done, [`1a1f6ff`][TST-1] | [`tests/host/`](../tests/host/) |
| TST-2 | Demo script on the target that runs the video's sequence and checks the pendulum never crashed | P0 | Three runs in a row pass | Done, [`f52d472`][TST-2] | [run 1](evidence/runs_2026-12-02_audit/run_1.txt), [run 2](evidence/runs_2026-12-02_audit/run_2.txt), [run 3](evidence/runs_2026-12-02_audit/run_3.txt) |
| TST-3 | Measurements: detection-to-switch time, IPC RTT, tick jitter, black box overhead | P1 | A table in the README | Done, [`26f2aab`][TST-3] | [RESULTS.md](RESULTS.md), [numbers](evidence/2026-12-02_tst3_kvm_numbers.md) |

[TST-1]: https://github.com/SantiagoNCarlos/canary/commit/1a1f6ff
[TST-2]: https://github.com/SantiagoNCarlos/canary/commit/f52d472
[TST-3]: https://github.com/SantiagoNCarlos/canary/commit/26f2aab

## Documentation

| ID | Requirement | P | Acceptance | Status | Evidence |
| --- | --- | --- | --- | --- | --- |
| DOC-1 | README: pitch, demo, architecture, build and run, where QNX is used | P0 | Someone outside the team can reproduce it | Done, [`999bc1a`][DOC-1] | [README](../README.md), [BUILD.md](BUILD.md) |
| DOC-2 | Architecture document: design, decisions and why QNX | P1 | Linked from the README | Done, [`58e00a4`][DOC-2] | [ARCHITECTURE.md](ARCHITECTURE.md) |
| DOC-3 | Codelab: supervising an untrusted process with deadlines on QNX 8.0, self-contained | P1 | Someone new to QNX finishes it in QEMU in under an hour; it is published | Open: written and validated on KVM and TCG, publication pending | [codelab](../codelab/supervise-untrusted-process-qnx.md) |

[DOC-1]: https://github.com/SantiagoNCarlos/canary/commit/999bc1a
[DOC-2]: https://github.com/SantiagoNCarlos/canary/commit/58e00a4
