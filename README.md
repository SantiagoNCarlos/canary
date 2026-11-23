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

## QNX features used

Filled in as features land (requirement `QNX-2`).

| Mechanism | Where | Problem it solves | How to verify |
| --- | --- | --- | --- |
| Periodic pulse timer (`timer_create` + `SIGEV_PULSE_INIT`) | `target/lib/rt.c` | deterministic 100 Hz tick without busy waiting | `make run BIN=envprobe` |

## License

Apache-2.0, see [LICENSE](LICENSE).
