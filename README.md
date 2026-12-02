# Canary

**Safe over-the-air updates for untrusted AI controllers on QNX 8.0.**

Canary is a runtime supervisor for QNX SDP 8.0 that lets a robot receive a new AI
model without stopping and without putting anyone at risk. A new model first runs in
**shadow** (it computes but never actuates), is **promoted** atomically only if it
respects the safety envelope and its deadlines, goes through **probation**, and is
**rolled back** in the same 10 ms control tick if it misbehaves. A verified LQR
controller, QNX message passing with per-call deadlines, fixed-priority channels,
the High Availability Manager, security policies and a hash-chained black box back
it up.

> Status: early development for the QNX Global Hackathon 2026 (Robotics & Medical).

## Requirements

| What | Version |
| --- | --- |
| QNX SDP | 8.0 (`~/qnx800`, `source ~/qnx800/qnxsdp-env.sh`) |
| Target | QNX 8.0 on QEMU x86_64 (image built with `mkqnximage --type=qemu`) |
| Toolchain | `qcc -Vgcc_ntox86_64` (gcc 12.2, x86_64), C11 |
| Build host | Ubuntu x86_64 (an OrbStack VM on macOS in our setup), Python 3.10+ |
| Target access | an ssh alias `qnx` that reaches the QEMU guest as root (key auth) |

## Build and run

```sh
make target          # build all QNX binaries into build/x86_64/
make test            # host unit tests (C + Python)
make check-target    # is the QEMU guest reachable?
make deploy          # copy binaries and scripts to qnx:/data/canary
make start           # start the system in the background
make status          # processes, priorities, status
make logs            # slog2 output of the canary_* buffer sets
make stop
make run BIN=envprobe T=15 ARGS="-n 500"   # run one binary with a timeout
```

Useful variants: `PLANT_ARGS="-t 0.3" make start` (start with the pole at 0.3 rad),
`AI=v2 SUP_ARGS="-a v2" make start` (start a `ctrl_ai` instance for `models/v2.cnry`
and fly it), `SUP_ARGS="-a test" make start` (use the AI served as `canary/ai/test`).

HAM is not part of the QEMU image: install `com.qnx.qnx800.target.os_services.ham` in
the SDP (QNX Software Center); `make deploy` then copies `ham`, `hamctrl` and
`libham.so.2` to `/data/canary` on every deploy, and `make start` starts `ham` first.

Model lifecycle from the QNX shell (`model_mgr` serves `/dev/canary`):

```sh
cat /dev/canary/status                                # modes, models, shadow score, events
echo /data/canary/models/v4.cnry > /dev/canary/deploy # validate, spawn ctrl_ai v4, shadow it
echo 16 > /dev/canary/kick                            # 16 N for 100 ms ("<N> [ms]")
echo 1 > /dev/canary/rollback                         # manual rollback of the active model
echo "v4 hang" > /dev/canary/fault                    # hang | clear | crash
cat /dev/canary/config                                # deadlines and thresholds
```

A deployed model is evaluated in shadow for 10 s (live checks plus digital-twin rollouts),
promoted atomically between two ticks, kept on probation for 20 s, and rolled back to the
previous model in the same tick if it commits a violation that is its own fault (section 4.5
of the brief: authority vs. blame).

Demo models and calibration: `make models` (v2, v3, v4 into `build/models/`),
`make kick-sweep` (demo kick, plot in `docs/evidence/`).

On-target checks (after `make deploy`):

```sh
make run BIN=plant_sim T=10 ARGS="-t 0.05 -n 120" | host/.venv/bin/python tests/target/check_plant_fall.py
ssh qnx sh /data/canary/scripts/test_sup2_hang.sh       # AI hang -> ctrl_safe in the same tick
ssh qnx sh /data/canary/scripts/test_sup3_faults.sh     # V1-V4 validation and recovery hysteresis
ssh qnx sh /data/canary/scripts/test_ham1.sh            # HAM restarts a crashed / hung ctrl_ai
ssh qnx DEPLOY=1 sh /data/canary/scripts/test_sup56.sh  # shadow, promotion, probation, rollback via /dev/canary
ssh qnx sh /data/canary/scripts/test_sup8_ham2.sh       # HAM-2 pulses and automatic reconnection
ssh qnx sh /data/canary/scripts/test_bb.sh              # black box: HAM event, kill -9 of the supervisor
make bbfetch                                             # copy the dumps and verify the hash chain + anchors (run while the system is up)
host/.venv/bin/python host/anchor_log.py                 # on the Mac: keep the black box anchors sent over UDP
ssh qnx sh /data/canary/scripts/test_iso1.sh            # ctrl_ai isolation self-test
```

> QEMU emulates x86 on Apple Silicon (TCG), so the 10 ms timer jitters by about
> +/-3 ms. Canary reports relative margins against deadlines, not absolute latencies.

Every target command is non-interactive (`ssh -o BatchMode=yes`, no tty) and bounded
by a timeout, so it is safe to drive from scripts and CI.

## Repository layout

| Path | What |
| --- | --- |
| `common/` | `params.json` (single source of parameters), cart-pole dynamics, shared headers |
| `target/` | QNX processes (`plant_sim`, `supervisor`, `ctrl_safe`, `ctrl_ai`, `model_mgr`, `actuator_drv`, `blackbox`, `telemetry`), helpers in `target/lib`, tools in `target/tools` |
| `host/` | Python: LQR design, model training/export, dashboard, black-box verifier |
| `scripts/` | non-interactive build-host scripts behind the Makefile targets |
| `tests/` | host tests and on-target test scripts |
| `docs/` | architecture, codelab, evidence |

Live dashboard (on the Mac, from the repo root; it listens on UDP 5555, so stop `host/anchor_log.py` first):

```sh
python3 host/dashboard/dashboard.py            # then open http://localhost:8080
python3 host/dashboard/dashboard.py --replay docs/evidence/2026-11-25_telemetry_demo.log   # a recorded demo
```

The page shows the cart-pole (pole coloured by who commands), the forces of the last 10 s over
who commanded, the counters (the same as `/dev/canary/status`), the energy V(x)/c_max against
the safe limit and the latest events (kicks included). To record a new demo on the target for
`--replay`: `sh /data/canary/scripts/rec_demo.sh` (v3 rejected, v4 promoted, kick, rollback).
Screenshots: `docs/evidence/dashboard/`.

The default destination of the telemetry is `10.0.2.2:5555` (`common/params.json` →
`telemetry`), which is the Mac as seen from QEMU; `make start` uses it. **Optional, only to
watch the target live from a machine QEMU's network does not reach** (for us, the build VM): a
second telemetry instance sends to the target's loopback, `canary_udprx -a` writes the
datagrams to a file, and ssh carries the file to a dashboard that reads stdin:

```sh
ssh -o BatchMode=yes qnx '/data/canary/bin/canary_udprx -p 5599 -a -n 100000000 -t 3600 > /data/canary/log/live.log 2>/dev/null &
                         /data/canary/bin/telemetry -h 127.0.0.1 -p 5599 >/dev/null 2>&1 & echo $! > /data/canary/log/live_tel.pid'
ssh -o BatchMode=yes qnx tail -f /data/canary/log/live.log | python3 host/dashboard/dashboard.py --stdin
ssh -o BatchMode=yes qnx 'kill $(cat /data/canary/log/live_tel.pid); slay -f canary_udprx'   # when done
```

The default telemetry instance keeps sending to the Mac meanwhile. The second one doubles the
network load on the target (measured in `docs/evidence/2026-11-25_v1_trace.md`), so it is not
used for measurements.

### Optional: KVM target (`TARGET=kvm`)

The same x86_64 image can run under QEMU/KVM on a Linux x86 machine, which removes most of the
TCG timer jitter. Every target command takes `TARGET=kvm`: `make check-target`, `deploy`,
`start`, `stop`, `status` and `logs`. The default stays `TARGET=tcg`.

1. On the Linux machine (with `/dev/kvm`, `qemu-system-x86`, `tmux`): copy `ifs.bin`,
   `disk-qemu`, `disk-qemu.vmdk`, `di.params` and then `build/build.date` from the image's
   `output/` into `~/qnx-qemu/x86/src/`. Copy `scripts/kvm/boot-kvm.sh` to
   `~/qnx-qemu/boot-kvm.sh` and run it with `tmux new -d -s qemu-kvm ~/qnx-qemu/boot-kvm.sh`.
   The image is copied into place only when `build.date` changes, so a restart keeps `/data`.
2. On the build host, add two ssh aliases. QEMU forwards the guest's ssh on 127.0.0.1:2222 of
   the server only:
   ```
   Host kvmhost
     HostName <server address>
     User <user>
     BatchMode yes
   Host qnx-kvm
     HostName 127.0.0.1
     Port 2222
     User root
     ProxyJump kvmhost
   ```
3. The guest reaches the network through the server's NAT, not through `10.0.2.2`. Tell
   `make deploy TARGET=kvm` where the dashboard listens. Create `common/params.local.json`,
   which git ignores, so addresses of your network never enter the repository:
   ```json
   { "telemetry": { "targets": { "kvm": { "host": "<dashboard machine address>", "port": 5555 } } } }
   ```
   `make deploy` writes the destination into `/data/canary/target.env` on the target, and every
   start uses it.


How the whole system works (processes, the 10 ms tick, blame rules, model states, safety vs. availability): [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## QNX features used

Filled in as features land (requirement `QNX-2`).

| Mechanism | Where | Problem it solves | How to verify |
| --- | --- | --- | --- |
| Periodic pulse timer (`timer_create` + `SIGEV_PULSE_INIT`) | `target/lib/rt.c`, `plant_sim`, `supervisor` | deterministic 100 Hz tick without busy waiting; the pulse carries the thread priority | `make run BIN=envprobe`, `make status` (rate, min/max period) |
| `SCHED_FIFO` priorities (plant 60 > actuator 58 > supervisor 55 > ctrl_safe 50 > AI 20 > telemetry 10) | `rt_set_fifo()` in every process, values in `common/params.json` | the safety path always preempts the untrusted AI | `make status` |
| Synchronous message passing (`name_attach` / `name_open` / `MsgSend` / `MsgReply`) | `target/lib/ipc.c`, all servers | one request/reply per tick between supervisor, controllers and actuator ECU | `make status` (RTT max per link) |
| `TimerTimeout(_NTO_TIMEOUT_SEND \| _NTO_TIMEOUT_REPLY)` on every call | `ipc_send_deadline()` in `target/lib/ipc.c`, `supervisor` | a slow or hung AI is detected in the same tick and `u_safe` is applied instead | `target/scripts/test_sup2_hang.sh`, `docs/evidence/2026-11-23_sup2_hang.md` |
| Custom channel flags via `ChannelCreate` + `dispatch_create_channel` (no `_NTO_CHF_UNBLOCK`, optional `_NTO_CHF_FIXED_PRIORITY`) | `ipc_server_attach()` | with `_NTO_CHF_UNBLOCK` (the `name_attach` default) a hung server keeps its REPLY-blocked client blocked forever, defeating the deadline | `test_sup2_hang.sh -U` reproduces the failure (plant CRASHED) |
| Shared memory + lock-free seqlock (`shm_open` / `mmap`) | `common/canary_shm.h`, `plant_sim`, `supervisor`, `telemetry` | readers never block the 100 Hz writers | `canary_stat` |
| `slog2` logging | `target/lib/log.c` | event logs from inside the real-time loop without blocking I/O | `make logs` |
| Two threads with explicit priorities (`pthread_attr_setinheritsched(PTHREAD_EXPLICIT_SCHED)`, `SCHED_FIFO` 55 and 25) | `target/supervisor/main.c`, `eval.c` | twin rollouts and rule (c) verdicts never delay the 10 ms loop; the eval thread runs below everything on the control path | `test_sup56.sh`: `loop_max` and AI misses in `cat /dev/canary/status` |
| `MsgSendPulse` between the threads, no mutex (`ChannelCreate(_NTO_CHF_FIXED_PRIORITY)`, `ConnectAttach(_NTO_SIDE_CHANNEL)`) | `eval_start()` in `target/supervisor/eval.c` | the 10 ms loop wakes the eval thread without blocking (pulses are non-blocking) and never waits on a lock held by a prio-25 thread; fixed priority so no pulse changes the eval thread's priority | `test_sup56.sh` |
| HAM notify-pulse conditions on another process's entity (`ham_entity_handle`, `ham_condition(CONDDEATH / CONDHBEATMISSEDHIGH)`, `ham_action_notify_pulse`) | `target/supervisor/ham_notify.c` | HAM tells the supervisor when an AI instance died or stopped beating (HAM-2); re-armed on every restarted instance; the supervisor re-opens the connection by itself (SUP-8) | `target/scripts/test_sup8_ham2.sh` |
| Resource manager (`resmgr_attach`, `iofunc_*`, `dispatch_*`) | `target/model_mgr/main.c` | `/dev/canary/{status,deploy,rollback,kick,fault,config}`: the whole lifecycle from a shell with `cat`/`echo`, permissions from the path manager | `ls -l /dev/canary`, `DEPLOY=1 test_sup56.sh` |
| `posix_spawn` with `POSIX_SPAWN_SETSCHEDULER` / `SETSCHEDPARAM` | `spawn_instance()` in `model_mgr` | a deployed model starts as its own process, directly at `SCHED_FIFO` 20 | `pidin -p ctrl_ai -F "%a %p %N"` |
| `ConnectServerInfo()` | `instance_pid()` in `model_mgr` | finds the pid serving `canary/ai/<ver>` even after HAM restarted it under a new pid (fault injection) | `echo "v2 crash" > /dev/canary/fault` |
| `posix_spawnattr_setcred`, `setrlimit`, `procmgr_ability(DENY \| LOCK)` | `spawn_instance()` in `target/model_mgr/main.c`, `target/ctrl_ai/isolate.c` | the untrusted model runs as uid 1001 with no supplementary group, no ability, 32 MB of address space, no core dump and no way to open a file | `target/scripts/test_iso1.sh` (`ctrl_ai -T`), `pidin -p ctrl_ai abilities` |
| Shared-memory flight recorder with a SHA-256 hash chain | `common/canary_bb.c`, `bb_put()` in `target/supervisor/main.c`, `target/blackbox/main.c` | every tick and decision is recorded, survives a crash of the supervisor, and any later change to a record is detectable | `target/scripts/test_bb.sh`, `make bbfetch` (`host/bbverify.py`) |
| High Availability Manager, external attach (`ham_attach(name, 0, pid)`, `ham_condition(CONDDEATH)`, `ham_action_restart`) | `target/model_mgr/ham_ext.c`; hang killer in `target/model_mgr/main.c`; `ham`/`libham` deployed from the SDP | a crashed instance is restarted by HAM; a hung one is killed by `model_mgr` after 10 blamed timeouts and then restarted by HAM. The untrusted process never holds a HAM connection | `target/scripts/test_ham1.sh` (hang → back on the model in ~1.2 s) |

## License

Apache-2.0, see [LICENSE](LICENSE).
