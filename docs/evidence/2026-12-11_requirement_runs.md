# Requirement runs on KVM (2026-12-11)

These requirements were Done but linked only to a script or to the code. This file keeps one run
of each acceptance check, made on QNX 8.0 under QEMU/KVM (2 vCPUs, `kvm` profile) with the code
that includes the HAM-3 and MM-4 changes. The raw output is in
[`runs_2026-12-11_reqs/`](runs_2026-12-11_reqs/).

## PLT-2: the plant falls as in Python

```sh
make run BIN=plant_sim T=10 ARGS="-t 0.05 -n 120" | host/.venv/bin/python tests/target/check_plant_fall.py
```

`compared 107 ticks (1.07 s, until the pole passed pi/2), max abs error 0`, PASS
([trajectory](runs_2026-12-11_reqs/plt2_plant_sim.txt), [check](runs_2026-12-11_reqs/plt2_check.txt)).

## AI-3: inference on QNX matches Python

1000 seeded random states (`check_ai_inference.py gen`), sent to the running v2 instance with
`canary_aiprobe -n v2`, then compared with the Python inference of `build/models/v2.cnry`:
`1000 states, max |u_qnx - u_python| = 5.57e-06 N`, PASS, against an acceptance bound of 1e-4
([states](runs_2026-12-11_reqs/ai3_states.txt), [answers](runs_2026-12-11_reqs/ai3_out.txt),
[check](runs_2026-12-11_reqs/ai3_check.txt)).

## MM-3: no orphan instances after several deploys

`test_mm3.sh`: deploy v3 (rejected), v4 (promoted, then a manual rollback), v4 again (rolled back
after the demo kick). Every instance without a role is terminated and detached from HAM, there are
never more than 3, and only v2 runs at the end. 13 checks, RESULT: PASS
([output](runs_2026-12-11_reqs/mm3_test_mm3.txt)).

## ENV-3: the image

`envprobe` on the running image: root shell, a 1 ms kernel clock, `SCHED_FIFO` 55 allowed, and a
10 ms timer over 299 periods with mean 10,000.4 µs, min 9,786.3 µs, max 10,208.5 µs and no
period over 15 ms ([output](runs_2026-12-11_reqs/env3_envprobe.txt)). The other findings of
ENV-3 (HAM deployed, uid 1001, the persistent `/data` path, secpol, `tracelogger`) are exercised
by `test_ham1.sh`, `test_iso1.sh` and `test_bb.sh`, which passed on the same day.

## ENV-5 and ENV-6: one command starts the system, no command hangs

`check-target`, `stop`, `start`, `status`, `logs` and `stop` again, each with its exit code and
duration ([output](runs_2026-12-11_reqs/env5_env6_make_targets.txt)):

| Command | Exit | Time |
| --- | --- | --- |
| `make check-target` | 0 | 2.8 s |
| `make stop` | 0 | 6.3 s |
| `make start` | 0 | 4.5 s |
| `make status` | 0 | 4.6 s |
| `make logs` | 0 | 4.5 s |
| `make stop` | 0 | 7.4 s |

`make start` runs `canary_start.sh`, which started HAM, `blackbox`, `plant_sim`, `actuator_drv`,
`ctrl_safe`, `model_mgr`, the supervisor and `telemetry` in that order. `make deploy` (SHA-256 of
every file checked), `make run` (PLT-2 above) and `make demo` ran on the same day as well.

The priorities, read with `pidin` with v2 active and right after a read of `/dev/canary/status`
from a shell at priority 10 ([output](runs_2026-12-11_reqs/priorities_pidin.txt)):

| Process | `pidin` | Why |
| --- | --- | --- |
| `plant_sim`, `actuator_drv`, `ctrl_safe` | 55f | their channels inherit the supervisor's 55 while they serve it |
| supervisor | 55f main, 54f callers, 25f eval | |
| `blackbox` | 40f | |
| `model_mgr` | 30f, both threads | `/dev/canary` has `_NTO_CHF_FIXED_PRIORITY` (MM-4) |
| `ctrl_ai` v2 | 20f | its channel has `_NTO_CHF_FIXED_PRIORITY` |
| `telemetry` | 10f | |
| `ham` | two processes: HAM and its Guardian | |
