# 2026-11-25 - ctrl_ai out of HAM (HAM-1 redesign, ISO-1 gap 2 closed)

Commit `d75397f`. QNX 8.0 on QEMU x86_64.

## Why

The instance used to self-attach to HAM as root and kept `/proc/ham/.ctl` open, write mode, for its heartbeats. HAM checks permissions when that file is opened. A compromised `ctrl_ai` could therefore keep using a root-opened connection, for example to register a restart action with any command line, which HAM would then run as root.

## What changed

| Before | Now |
| --- | --- |
| `ctrl_ai` starts as root, attaches to HAM, drops to 1001 | `model_mgr` spawns it directly as 1001:1001 (`posix_spawnattr_setcred` + `POSIX_SPAWN_SETCRED`, sched params in the spawn) |
| heartbeat every 250 ms from the serving thread; HAM kills it after 2 missed 1 s beats | no heartbeat. The supervisor counts blamed V1 timeouts; at `ham.hang_kill_v1` = 10 in a row (platform ticks skipped) it publishes a kill request (shm + HANG event in the black box). `model_mgr` checks `/proc/<pid>/exefile` ends in `/ctrl_ai` and sends SIGKILL |
| self-attached entity with restart | `model_mgr`: `ham_attach("canary_ai_<ver>", 0, pid, NULL, 0)` + CONDDEATH → `ham_action_restart(line)` |
| fds 0–3 (3 = `/proc/ham/.ctl`), NOFILE 4 | fds 0–2, NOFILE 3 |
| HAM-2: death + missed-heartbeat pulses | death pulse only (HAM rejects a missed-heartbeat condition on an entity with no heartbeat: EINVAL) |

## Two things found on the way

1. **Supplementary groups are inherited.** A child spawned with `posix_spawnattr_setcred` kept `model_mgr`'s supplementary group 0. `ctrl_ai` refused to run, which was correct. `model_mgr` (root) now clears its own list at start-up.
2. **HAM restarts with the instance's uid but HAM's own supplementary groups**, which came from the root shell, so again group 0. The restarted instance refused to run and exited; HAM saw that exit as a death and restarted it in a tight loop.
   - **Fix:** HAM is started through `target/tools/canary_nogroups` (`setgroups(0, NULL)` + `execv`).
   - **Guard:** a `ctrl_ai` that cannot start isolated now waits 1 s before exiting, so any future failure of this kind retries at most once a second.
   - The plant stayed safe throughout: SAFE, never CRASHED.

## Measured recovery (`test_ham1.sh`, two runs, slog2 time stamps)

| Fault | Same tick | Kill request | SIGKILL | HAM restart | Reconnect | Back on the model |
| --- | --- | --- | --- | --- | --- | --- |
| hang (SIGUSR1) | SAFE | +110 ms | +1–3 ms | +4–6 ms | +100 ms | **≈ 1.22 s** (before: ≈ 3 s; detection alone took 2.0 s) |
| crash (SEGV) | SAFE | – | – | HAM pulse 0–6 ms | +100 ms | **≈ 1.10 s** |

## Regression

| Test | Result |
| --- | --- |
| `test_ham1.sh` × 3 | PASS |
| `test_sup8_ham2.sh` | PASS (death pulse, HANG event, the second crash also notified) |
| `test_iso1.sh` | PASS: both start paths (spawned as 1001; dropped from root by `ctrl_ai -T`); no HAM fd; the HAM-restarted instance is isolated |
| `test_bb.sh` | PASS |
| `test_sup56.sh` × 3 | 17/17 |
