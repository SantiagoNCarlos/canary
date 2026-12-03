# Canary

**Update the AI of a running machine without putting it at risk.**

Canary is a runtime supervisor for QNX 8.0. It lets a robot take a new AI model while it keeps
running. The new model first runs in **shadow**, where it computes but never acts. It is then
**promoted** and put on **probation**. If it misbehaves, it is **rolled back** within the same
10 ms control cycle, and a verified controller holds the machine meanwhile. The safety core
stays the same whatever the model is: only one isolated, untrusted process changes.

![The Canary dashboard replaying a demo recorded on QNX 8.0 (QEMU/KVM)](docs/media/dashboard_demo.gif)

*A demo recorded on QNX 8.0 and replayed on the dashboard:*
- *Model v4 is promoted and starts its probation (blue).*
- *A 16 N push hits the cart. v4's next command would have taken the pendulum out of the safe
  region, so it is rolled back in that same tick, and the verified LQR takes over (orange).*
- *Once the pendulum has been upright again for 1 s, the previous model, v2, is back in command
  (green), about 3 s after the push.*
- *Without Canary, the same model and the same push make the pendulum fall in 5 of 5 runs.*

Built for the QNX Global Hackathon 2026 (Robotics & Medical). Everything runs on QNX SDP 8.0 in
QEMU x86_64; no hardware is needed. How it works in depth: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Contents

- [The problem](#the-problem)
- [How it works](#how-it-works)
- [QNX features used](#qnx-features-used)
- [Results](#results)
- [Engineering quality](#engineering-quality)
- [Build and run](#build-and-run)
- [Limitations and future work](#limitations-and-future-work)
- [License](#license)

## The problem

Robots, cobots, infusion pumps and surgical assistants are starting to run learned
controllers: Physical AI. The hard part is not certifying the machine once. It is **improving
the AI without redoing the safety case every time the model changes.** QNX describes the answer
as isolating AI, control and safety from each other, so that the AI can be updated with minimal
impact.

Canary is that separation, running:

- **The safety core never changes when the model changes.** It is made of the supervisor, a
  verified LQR controller (`ctrl_safe`), the actuator path and the black box. They are trusted,
  root-owned and high-priority.
- **The model is an untrusted process.** Each version runs in its own process at a low fixed
  priority, without privileges, under a security policy, and with a deadline on every answer.
  A new version is one more process. Nothing else is rebuilt.
- **Every update goes through the same gate:** shadow, promotion, probation, and rollback in
  the same tick. Every decision is recorded in a hash-chained black box.

The demo plant is an inverted pendulum on a cart, simulated at 100 Hz. It is unstable and fast:
a bad command shows within tenths of a second. That is why the timing matters.

## How it works

```
 deploy vN ──► SHADOW ─────(10 s, nothing blamed)─────► PROBATION ──(20 s, nothing blamed)──► STABLE
                 │  computes on the real state,            │  commands the machine,
                 │  never acts; also flown in a            │  the previous model stays
                 │  digital twin from perturbed states     │  connected as a hot standby
                 ▼                                         ▼
             REJECTED                           ROLLBACK to the previous model,
                                                in the tick of the blamed fault
```

Every 10 ms the supervisor asks the verified controller and the AI for a force, checks the AI's
answer, and sends one force to the actuator. It answers two separate questions:

**Authority: who commands this tick?** This protects the machine, and it is the classic Simplex
rule. The AI's force is applied only if:
- it arrived within its 3 ms deadline;
- it is a number within ±10 N;
- it does not jump faster than the actuator allows;
- one step ahead, it keeps the state inside the safe region.

Anything else, and the verified LQR commands **in that same tick**. The same holds whenever the
state is already outside the safe region, whatever the AI says.

**Blame: was it the model's fault?** This decides rejection in shadow and rollback on probation.
It counts only faults the model caused:
- **(a)** It missed its deadline while the supervisor itself was on time, returned an invalid
  number, or jumped much more than the LQR did in the same tick.
- **(b)** Its force would push the state out of the safe region, while the LQR's force would
  have kept it in.
- **(c)** After the state left the safe region, the digital twin flies 1 s from that state twice:
  once with the model, once with the LQR. The model is guilty only if its run fails and the
  LQR's does not.

So a push from outside hands control to the LQR, but it does not make a good model guilty. A
model that could not have handled that push is rolled back. In the demo, v4 (a model trained on
the wrong pendulum length) is caught by (b) or (c), depending on where the push falls inside the
10 ms tick. Both catch it within a few ticks of each other, and the pendulum never falls.

The processes, with their `SCHED_FIFO` priorities (higher runs first):

```
 plant_sim 60 ◄── actuator_drv 58 ◄── supervisor 55 ──► ctrl_safe 50 (verified LQR)
 (simulated       (the only path       │  AI callers 54
  cart-pole)       to the actuator)    │  eval thread 25 ───► digital twin, rules (b)/(c)
                                       └── MsgSend + TimerTimeout ──► ctrl_ai v2 / v4 ... 20
 blackbox 40   model_mgr 30 (/dev/canary, spawns each model, HAM)   telemetry 10 ──UDP──► dashboard
```

The priority of each process, why it has it, and every rule in detail:
[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## QNX features used

Each row names the code and a command or test that shows the feature at work. The commands run
in the QNX shell (`ssh qnx-kvm`) or from the build host with `make`.

| Mechanism | Where (file / function) | Problem it solves | How to verify |
| --- | --- | --- | --- |
| **Microkernel process isolation**: one process per model version | `target/ctrl_ai/`, `spawn_instance()` in `target/model_mgr/main.c` | a crashing or misbehaving model cannot corrupt the supervisor's memory; a new model is one more process, not a rebuild | `echo "v2 crash" > /dev/canary/fault`: `ctrl_safe` commands in the same tick, and HAM brings the model back |
| **`SCHED_FIFO` priorities** and the **unprivileged priority ceiling** (`procnto -P 21`) | `rt_set_fifo()` in `target/lib/rt.c`, values in `common/params.json`; `image/local/opt_scripts/opt_unpriv_prio` | the safety path always preempts the AI, and an unprivileged AI cannot raise itself above 20 | `make status`; `test_iso1.sh` (priorities 21–100 denied) |
| **Periodic pulse timer**, absolute and `TIMER_PRECISE` (`timer_create` + `SIGEV_PULSE_INIT`) | `rt_periodic_pulse_timer_abs()` in `target/lib/rt.c`; `plant_sim`, `supervisor` | a 100 Hz tick without busy waiting; the supervisor measures its own wake-up lateness against the timer's phase, so a late platform is never blamed on the model | `cat /dev/canary/status` (`wake_late` histogram, `platform_faults`) |
| **Synchronous message passing** (`name_attach`, `name_open`, `MsgSend`, `MsgReceive`, `MsgReply`) | `target/lib/ipc.c`, every server | one bounded request and reply per tick between the supervisor, the controllers and the actuator | `cat /dev/canary/status` (`rtt_us p50/p99/max` of each link) |
| **`TimerTimeout` on every send** | `ipc_send_deadline()` in `target/lib/ipc.c`; `ai_call()` in `target/supervisor/ai_call.c` | a slow or hung model is detected in the same tick, and `u_safe` is applied instead | `echo "v2 hang" > /dev/canary/fault`; `test_sup2_hang.sh`; the kernel trace in [QNX-1](docs/evidence/2026-12-02_qnx1_hang_trace.md) |
| **`_NTO_CHF_FIXED_PRIORITY`** on the model's channel (**finding 1**, below) | `ipc_server_attach()` in `target/lib/ipc.c`, called by `target/ctrl_ai/main.c` | without it, a hung model inherits the supervisor's priority 55 and spins there | `test_qnx3_inherit.sh fixed\|inherit load\|noload` |
| **AI caller threads**: a pulse to a caller, then the loop waits on its own channel with `TimerTimeout(_NTO_TIMEOUT_RECEIVE)` (**finding 2**, below) | `target/supervisor/ai_call.c` | the 10 ms loop never blocks on an untrusted server, so its deadline holds even when the model cannot get a CPU | `test_tmo_starved.sh` (case E: 0 ticks lost); `tmo_minimal` |
| **Channels without `_NTO_CHF_UNBLOCK`**, plus a **watchdog** over untrusted servers | `ipc_server_attach()`; `wd_enter()`/`wd_leave()` in `target/supervisor/eval.c`; `hang_killer()` in `target/model_mgr/main.c` | `TimerTimeout` does not release a client from a server that sets `_NTO_CHF_UNBLOCK` and ignores unblock pulses; a hostile model doing that is killed within about 1 s | `test_review.sh` (reproducers R1a, R1b, run with `hostile_ai`) |
| **Pulses between threads** (`MsgSendPulse`), fixed-priority private channels | `eval_start()` in `target/supervisor/eval.c`, `target/supervisor/main.c` | the 10 ms loop wakes the slower eval thread without blocking and without sharing a lock with a lower-priority thread | `cat /dev/canary/status` (`loop_max_us`, `overruns`) |
| **Shared memory** (`shm_open`, `mmap`) with a lock-free seqlock | `common/canary_shm.h`, `plant_sim`, `supervisor`, `telemetry` | readers never block the 100 Hz writers | `canary_stat` |
| **Resource manager** (`resmgr_attach`, `iofunc_*`, `dispatch_*`) | `target/model_mgr/main.c` | the whole model lifecycle from a shell: `/dev/canary/{status,deploy,rollback,kick,fault,config}` | `ls -l /dev/canary`; every step of `make demo` |
| **`posix_spawn`** with credentials, scheduling and a **secpol type** (`posix_spawnattr_setcred`, `POSIX_SPAWN_SETSCHEDULER`, `secpol_posix_spawnattr_settypeid()`) | `spawn_instance()` in `target/model_mgr/main.c` | each model starts directly as `canary_ai` (uid 1001), at its priority, in its security type: it never runs as root | `pidin -p ctrl_ai -F "%a %p %N"` |
| **Abilities and limits** (`procmgr_ability` DENY and LOCK, `setrlimit`, sealed file descriptors) | `iso_limits()`, `iso_drop()`, `iso_seal_fds()` in `target/ctrl_ai/isolate.c` | the model cannot regain root, map physical memory, spawn processes, open files or raise its limits | `test_iso1.sh` (sections 1–3, `ctrl_ai -T`) |
| **`ConnectClientInfo()` on every message** | `ipc_client_ok()` in `target/lib/ipc.c`; actuator, plant, `ctrl_safe`, supervisor | trusted servers accept messages from root only. A server cannot refuse the `name_open()` itself, so the check is made on each message | `echo "v2 open_actuator" > /dev/canary/fault` on an image without secpol; `test_iso1.sh` section 4 |
| **Security policies** (secpol): type `canary_ai_t`, `secpolgenerate`, `secpol_transition_type()`, `on -T` | `image/secpol/canary.pol`, `target/tools/canary_exec.c`, `scripts/secpol_install.sh` (`make secpol`) | the model may connect only to its own channel: a connection to the actuator is refused by the kernel and logged | `echo "v2 open_actuator" > /dev/canary/fault`, then `cat /dev/secpolgenerate/errors`; `test_iso1.sh` section 5 |
| **High Availability Manager**, attached from outside by pid (`ham_attach`, `ham_condition(CONDDEATH)`, `ham_action_restart`) | `ham_ext_attach()` in `target/model_mgr/ham_ext.c` | a crashed model is restarted, and a hung one is killed and then restarted, in about 1.1–1.2 s. The model itself never holds a HAM connection | `test_ham1.sh` |
| **HAM notify pulses** on another process's entity (`ham_action_notify_pulse`) | `target/supervisor/ham_notify.c` | the supervisor learns of a model's death by pulse and reconnects by itself | `test_sup8_ham2.sh` |
| **`ConnectServerInfo()`** | `instance_pid()` in `target/model_mgr/main.c` | finds the pid that serves `canary/ai/<ver>`, even after HAM restarted it under a new pid | `echo "v2 crash" > /dev/canary/fault`, twice |
| **slog2** | `log_init()` in `target/lib/log.c` | logging from inside the real-time loop without blocking I/O | `make logs` |
| **Kernel event trace** (`tracelogger`) and the **System Profiler** | `target/scripts/trace_hang.sh`, `host/trace/kev_switch.py` | shows, call by call, a hung model's `MsgSend` timing out and `u_safe` reaching the actuator in the same tick | [QNX-1 evidence](docs/evidence/2026-12-02_qnx1_hang_trace.md), `.kev` in `docs/evidence/qnx1_trace/` |
| **Boot customization** (`mkqnximage` with a custom option and a `post_start` snippet) | `scripts/mkimage.sh`, `image/local/`, `image/snippets/post_start.canary` | the image carries the priority ceiling, the AI's user, the policy and an optional autostart | `make image` (the script checks each option in the build) |
| **`on -C`, `on -p`, `on -T`** | `test_qnx3_inherit.sh`, `test_tmo_starved.sh`, HAM's restart line | CPU pinning and priorities for the experiments; the secpol type for restarted models | the QNX-3 tests |

### What we learned about the QNX kernel

**1. A hung server takes its client's priority with it.** By default, a QNX server thread runs
at the priority of the client it is serving. If the model hangs while serving the supervisor (55),
it keeps spinning at 55, above the verified controller (50). We measured the whole control loop
lost for 3 s, not just a few missed deadlines. `_NTO_CHF_FIXED_PRIORITY` on the model's channel
keeps it at 20. Evidence: [priority inheritance](docs/evidence/2026-12-02_qnx3_priority_inheritance.md).

**2. A `TimerTimeout` deadline does not hold against a fixed-priority server that cannot run.**
We isolated this in a small program with no Canary code (`target/tools/tmo_minimal.c`). The
deadline holds while the client is queued, and once the server thread has run. It does not hold
when the message itself woke a RECEIVE-blocked, fixed-priority server thread that something of
intermediate priority keeps off the CPU. The client then stays REPLY-blocked past its deadline,
for as long as the starvation lasts: 1.5 s in the test, and 2.2 s with Canary's real model. We
did not find this case in the 8.0 documentation. The `TimerTimeout()` page names only servers
with `_NTO_CHF_UNBLOCK`. The fix is a design change: the 10 ms loop never sends to a model, a
caller thread does, and the loop waits on its own channel. Evidence:
[root cause](docs/evidence/2026-12-02_tmo_root_cause.md), [the fix](docs/evidence/2026-12-02_sup2_ai_caller.md).

So the fixed-priority channel is **necessary but not sufficient**: both are needed.

## Results

All numbers come from QNX 8.0 x86_64 in QEMU/KVM, with 2 vCPUs, on an Intel i3-4010U laptop
CPU. This is a VM on a modest CPU. **Read the values as relative magnitudes and margins against
the deadlines, not as hardware figures.**

### With and without Canary

The same model (v4) and the same 16 N, 100 ms push
([HOST-2 evidence](docs/evidence/2026-12-02_host2_nocanary.md)):

| | Runs | Outcome |
| --- | --- | --- |
| v4 drives the actuator directly (`rec_nocanary.sh`) | 5 | the pendulum falls in **5/5**, 1.32–1.37 s after the push |
| v4 on probation under Canary (`rec_demo.sh`), latest regression | 10 | v4 rolled back in **10/10**, 0 falls, 0 faults blamed on the good model |

Across the latest regression, 32 runs caught v4 on probation: rule (c) in 28 and rule (b) in 4,
always before the pendulum fell.

### Timing (TST-3)

300 s at rest, then 10 hangs of the active model
([evidence](docs/evidence/2026-12-02_tst3_kvm_numbers.md)). The main image runs secpol in open
mode. The image without secpol is shown for comparison.

| At rest (30,004 ticks) | With secpol: p50 / p99 / max | Without secpol: p50 / p99 / max |
| --- | --- | --- |
| supervisor → model round trip, inference included (deadline 3,000 µs) | 34 / 207 / 1,076 µs | 40 / 218 / 583 µs |
| time inside the model (receive → reply) | 15 / 51 / 236 µs | 16 / 57 / 280 µs |
| tick wake-up latency (timer pulse → supervisor running) | 149 / 303 / 2,048 µs | 193 / 366 / 1,993 µs |
| deadline misses, period overruns, platform faults | 0, 0, 0 | 0, 0, 0 |
| black box cost per tick (SHA-256 + copy), mean | 12.5 µs (0.13 % of the period) | 18.4 µs (0.18 %) |

| Hang of the active model, 10 times | With secpol | Without secpol |
| --- | --- | --- |
| detection and switch to `u_safe` | **same tick**, every time | same tick |
| the timed-out request (deadline 3,000 µs; the expiry is processed on the next clock tick) | 3,872–4,010 µs | 3,829–3,986 µs |
| hung model killed / restarted by HAM | +9 / +10–11 ticks | +9 / +10–11 ticks |
| back on the model, after 1 s of valid outputs | +120 ticks (≈ 1.2 s) | +120–121 ticks |
| platform faults during the fault phase | 15, all within ~0.6 s of a model restart | 0 |

The 15 late ticks with secpol are the cost of open mode: `secpolgenerate` watches the kernel
trace and learns from it, which delays an occasional tick by up to ~11 ms near a process start.
The supervisor counts them as platform faults and blames no model for them. The production path
is secure mode with a compiled policy (see [Limitations](#limitations-and-future-work)).

### The priority-inheritance trap and the deadline fix (QNX-3)

A hung model during a 3 s window, with an optional CPU-bound load at priority 40 on the model's
CPU. The metric is plant ticks without a fresh command: control-loop ticks lost
([evidence](docs/evidence/2026-12-02_qnx3_priority_inheritance.md),
[after the fix](docs/evidence/2026-12-02_sup2_ai_caller.md)).

| Model's channel | Load at 40 | Before: loop sends to the model | After: caller threads | Hung model runs at |
| --- | --- | --- | --- | --- |
| `_NTO_CHF_FIXED_PRIORITY` | no | 0 | 0 | 20 |
| `_NTO_CHF_FIXED_PRIORITY` | yes | **402** (deadline does not hold) | **0** | 20, starved |
| inherited (QNX default) | no | **298** (model spins at 55) | 0 | 54 |
| inherited (QNX default) | yes | **298** | 0 | 54 |

- Before the fix, the full system (real model, nothing pinned, one load per vCPU) lost **218**
  ticks. After the fix, it lost **0** in two runs.
- After the fix, a hung model without the flag still spins at its caller's 54, taking a whole CPU
  from everything below. So the flag stays.

The minimal program, with no Canary code (`tmo_minimal`, 3 runs each):

| Case | `MsgSend` with a 3 ms `TimerTimeout` returns after |
| --- | --- |
| server idle, no load | 47–48 µs, ok |
| request queued behind another one (SEND-blocked), loads on every CPU | 3.33–3.44 ms, ETIMEDOUT |
| server already ran with the request, then loads | 3.13–4.07 ms, ETIMEDOUT |
| **request wakes a fixed-priority server that the loads keep off the CPU** | **1,497 ms**, ETIMEDOUT only when the loads end |
| the same, without `_NTO_CHF_FIXED_PRIORITY` | 14.5–16.1 µs, ok |

### KVM against TCG

The same image and code ([evidence](docs/evidence/2026-12-02_kvm_vs_tcg.md)):

| | QEMU TCG on an Apple Silicon Mac | QEMU/KVM on a Linux x86 host |
| --- | --- | --- |
| bare 10 ms timer: mean / max lateness | 1.80 / 5.5 ms | 0.17 / 0.53 ms |
| at rest, 5 min: platform faults | 792 per minute | 0.2 per minute |
| `test_sup56`, 20 runs | 16 PASS; 2 timeouts wrongly blamed on a good model | **20 PASS**, 0 wrongly blamed |
| `rec_demo`, 10 runs: v4 rolled back | 10/10, by (b) 5 and (c) 5 | 10/10, by (c) 10 |

**TCG works, but it is not a real-time platform.** It emulates x86 on ARM, and now and then it
stalls the virtual CPU that runs a model while the supervisor's CPU keeps running. The supervisor
cannot tell that stall from a slow model, so it sometimes blames a good model: 16 of 20 and 5 of
6 test runs passed on TCG, against 20 of 20 on KVM. The error is conservative: a false rollback or rejection. The machine is never put
at risk, because `ctrl_safe` commands that tick. KVM is the reference target.

## Engineering quality

- **Code review with a clean context.** A separate reviewer, with no access to our reasoning,
  read the safety core. It found **19 issues: 2 high, 6 medium, 11 low**.
  - Both high-severity issues are fixed:
    - a hostile model could hold the supervisor's eval thread (R1);
    - a model deployed during another one's probation could be promoted (R2).
  - In all, 11 issues are fixed and 1 is partly fixed. The 7 deferred ones are listed in
    [Limitations](#limitations-and-future-work), each with its reason.
  - Each fix that could be shown on the target has a reproducer (`test_review.sh`,
    `hostile_ai`) that fails before the fix and passes after it.
  - [Review evidence](docs/evidence/2026-12-02_code_review.md).
- **Static analysis** (`make analyze`) runs three tools:
  - qcc with extra warnings;
  - host gcc 13 `-fanalyzer` over the QNX headers;
  - cppcheck.
  - It found two real defects, both fixed. The rest are reviewed, documented false positives.
- **MISRA C:2012 subset (mandatory and required rules) applied to the safety core; deviations
  documented in [docs/MISRA_DEVIATIONS.md](docs/MISRA_DEVIATIONS.md).** The only mandatory rule
  the checker reported (17.3, implicit declarations) is enforced by the build with
  `-Werror=implicit-function-declaration`.
- **Real-time rules in the 10 ms loop:**
  - no `malloc`, no `printf`, no blocking I/O;
  - a deadline on every IPC call;
  - slog2 for logging.
- **Tests:**
  - `make test`: host unit tests for the dynamics, the rules, CRC, SHA-256 and the model format.
  - On-target tests, one per requirement ([list below](#tests-on-the-target)).
  - `scripts/regression.sh`: the whole target regression. It runs a smoke pass of every test,
    then the batches, and stops at the first failure.
  - Latest regression on KVM: every single test passed, `test_sup56` passed 20/20, and
    `rec_demo` passed 10/10.
- **Reproducible deploys.** `make deploy` stops everything on the target and checks with `pidin`
  that nothing is left. After copying, it checks the SHA-256 of every file it copied. Test
  batches refuse to start against a target that does not match the local build.
- **Black box.** Every tick and every decision is recorded with a SHA-256 hash chain, and
  `host/bbverify.py` names the first altered record. The chain is anchored outside the target
  over UDP every second, so a rewritten tail is detected too.

## Build and run

### What you need

| What | Version / note |
| --- | --- |
| QNX SDP | 8.0 with a license (`source ~/qnx800/qnxsdp-env.sh`), plus the HAM package `com.qnx.qnx800.target.os_services.ham` from the QNX Software Center |
| Toolchain | `qcc -Vgcc_ntox86_64` (gcc 12.2), C11 |
| Host | Linux x86_64 with `/dev/kvm`, `qemu-system-x86_64`, `tmux`, Python 3.10+ |
| ssh | a key pair (`ssh-keygen -t ed25519` if you have none) |
| Target | QNX 8.0 x86_64 under QEMU/KVM, built by `make image` |

### From scratch on a Linux host with KVM

These steps were followed from a clean clone on 2026-12-02. That run had QEMU on a second Linux
machine, and the single-host layout below differs only in `SRC`. Details:
[reproducibility evidence](docs/evidence/2026-12-02_repro_from_scratch.md),
[image guide](image/README.md).

```sh
git clone <this repository> canary && cd canary
source ~/qnx800/qnxsdp-env.sh

# 1. Build and test on the host
make target                  # every QNX binary into build/x86_64/, -Wall -Wextra, no warnings
make test                    # host unit tests (creates the Python venv on first use)
make models                  # demo models v2, v3, v4 (deterministic, about 1 min)

# 2. Build the QNX image and boot it under KVM
make image                   # into ~/canary-image (IMAGE_DIR=...), with your ~/.ssh/id_ed25519.pub
SRC=~/canary-image/output tmux new -d -s qemu-kvm scripts/kvm/boot-kvm.sh
```

Add the target's ssh alias to `~/.ssh/config`. Each image build makes a new host key, so the
alias must not pin it:

```
Host qnx-kvm
  HostName 127.0.0.1
  Port 2222
  User root
  StrictHostKeyChecking no
  UserKnownHostsFile /dev/null
  LogLevel ERROR
```

```sh
# 3. Deploy, install the security policy, restart QEMU so the policy is loaded
make check-target            # "target ok (qnx-kvm)"
AUTOSTART=1 make deploy      # stop + pidin check, copy, SHA-256 check; Canary starts at every boot
make secpol                  # compile image/secpol/canary.pol into /data/var/secpol, sync
tmux kill-session -t qemu-kvm
SRC=~/canary-image/output tmux new -d -s qemu-kvm scripts/kvm/boot-kvm.sh

# 4. Run the demo sequence with its checks, three times
make demo N=3                # DEMO: PASS x3, black box verified on the host
```

**The dashboard.** Run `python3 host/dashboard/dashboard.py` and open http://localhost:8080. It
listens on UDP 5555, using the Python standard library only.
- On a single host, the target's default destination, `10.0.2.2`, is the machine running QEMU,
  so nothing needs configuring.
- If the dashboard runs elsewhere, put its address in `common/params.local.json`, which git
  ignores, then run `make deploy`:
  ```json
  { "telemetry": { "targets": { "kvm": { "host": "<dashboard address>", "port": 5555 } } } }
  ```
- What the page shows:
  - the cart-pole, coloured by who commands;
  - the forces of the last 10 s over bands of who commanded;
  - the events;
  - the counters of `/dev/canary/status`;
  - the timing counters: model round trip p50/p99, detection → `u_safe` applied in µs, and
    tick start → `u_safe`.
- Recorded runs play back with `--replay`:
  - `docs/evidence/2026-12-02_host1_demo_kvm.log`: the demo with Canary;
  - `docs/evidence/2026-12-02_nocanary_demo.log`: the same model and push without Canary.

**Driving it by hand.** In the QNX shell (`ssh qnx-kvm`), `model_mgr` serves `/dev/canary`:

```sh
cat /dev/canary/status                                # who commands, models, shadow score, counters, events
echo /data/canary/models/v4.cnry > /dev/canary/deploy # validate, spawn ctrl_ai v4, run it in shadow
echo 16 > /dev/canary/kick                            # push the cart: 16 N for 100 ms ("<N> [ms]")
echo 1 > /dev/canary/rollback                         # manual rollback of the active model
echo "v2 hang" > /dev/canary/fault                    # hang | clear | crash | nan | spike | slow <ms> | open_actuator
echo reset=1 > /dev/canary/config                     # stand the pendulum up again after a fall
cat /dev/canary/config                                # deadlines and thresholds
```

- To record the video's demo: `sh /data/canary/scripts/rec_demo.sh`. It shows v3 rejected in
  shadow, v4 promoted, the push, and the rollback.
- To record the contrast without Canary: `sh /data/canary/scripts/rec_nocanary.sh`.
- Both save the telemetry for `--replay`.

Other `make` targets: `start`, `stop`, `status`, `logs`, `run BIN=.. T=..`, `verify-deploy`,
`bbfetch` (copy and verify the black box dumps), `analyze`, `kick-sweep`. Every target command is
non-interactive (`ssh -o BatchMode=yes`, no tty) and bounded by a timeout.

### Alternative: macOS with QEMU TCG

The same image runs under QEMU's x86 emulation on a Mac. Every target command then takes
`TARGET=tcg`, which uses the ssh alias `qnx` (the guest's ssh, forwarded by QEMU) and the
`qemu` platform profile (2,000 µs). The guest reaches the Mac as `10.0.2.2`, so the dashboard
runs there without configuration. The functions are the same, but the timing is not: see
[KVM against TCG](#kvm-against-tcg).

### Tests on the target

Run any of them with `ssh qnx-kvm sh /data/canary/scripts/<name>`. `scripts/regression.sh <label>`
runs all of them.

| Test | What it checks |
| --- | --- |
| `test_sup2_hang.sh` | a hung model: `ctrl_safe` commands in the same tick |
| `test_sup3_faults.sh` | the checks V1–V4 and the recovery hysteresis |
| `DEPLOY=1 test_sup56.sh` | shadow, promotion, probation and rollback through `/dev/canary` |
| `test_ai5_faults.sh` | every fault of the real model (`hang`, `nan`, `spike`, `slow`, `crash`), and the switch timing counters |
| `test_ham1.sh` | HAM brings back a crashed or hung model |
| `test_sup8_ham2.sh` | HAM's death pulse, and the supervisor reconnecting by itself |
| `test_mm3.sh` | instances without a role are terminated |
| `test_iso1.sh` | the model's isolation: user, abilities, limits, priority ceiling, per-message checks, secpol |
| `test_bb.sh` | black box cost, events, survival of a `kill -9` of the supervisor |
| `test_kick.sh` | `/dev/canary/kick` with and without a duration, and invalid input refused |
| `test_plt5_reset.sh` | the plant falls past its limits, stays frozen, and `reset=1` stands it up |
| `test_review.sh` | the code review reproducers (R1a, R1b, R2, R8) |
| `test_qnx3_inherit.sh`, `test_tmo_starved.sh` | the two kernel findings (QNX-3) |
| `rec_demo.sh`, `rec_nocanary.sh`, `canary_demo.sh` | the demo with Canary, without it, and the video's sequence with a check at every step |

## Limitations and future work

- **Secpol in open mode.**
  - The image runs `secpolgenerate`, which learns the policy from the kernel trace. That costs
    late ticks of up to ~11 ms within about 0.5 s of a process start. They are counted as
    platform faults and never blamed on a model.
  - The cause was confirmed: with `secpolgenerate` blind, 0 late ticks in 16 cycles; with it
    watching, 9 ([evidence](docs/evidence/2026-12-02_secpol_open_jitter.md)).
  - Pre-starting the models (`rec_demo.sh --warmup`) was measured not to help.
  - The production path is a `--secpol=secure` image with a complete compiled policy for every
    process (ISO-4, not built).
- **TCG.** It is usable for development, but it sometimes blames a good model for a stalled
  virtual CPU. KVM is the reference.
- **A VM is not hardware.** On real hardware, two things remain to do:
  - the `hw` platform profile (200 µs) must be validated with `target/tools/timerlat`;
  - rule (b) needs a margin for model error. Here its one-step prediction is exact, because the
    plant and the supervisor's twin share `common/cartpole.c`. A real plant adds friction,
    parameter error and actuation delay.
- **Persistence on real hardware.** The black box ring is in RAM. Surviving a power cut needs
  preserved memory or direct writes to storage.
- **Optional hardware.** The actuator is a process in loopback mode. The design keeps it as the
  only path to the actuator, so a microcontroller with its own watchdog can take its place
  (not built).
- **Disturbance detection (SUP-9, not built).** A residual detector would compare each state
  with the one predicted in the tick before. It would see a push in its first tick, before the
  state reaches the edge of the safe region.
- **Deferred review findings.** None of them affects who commands a tick:

  | ID | Finding | Why deferred, mitigation |
  | --- | --- | --- |
  | R6 | a model can tell evaluation requests from real ones (the twin flag, uncounted twin timeouts, readable status shm), so it could game shadow and rule (c) | protocol change; the per-tick checks V1–V4 do not depend on it |
  | R7 | `name_open()` in the 10 ms loop on reconnect has no deadline | runs only after a trusted server is lost; it waits on the path manager, not on the server |
  | R9 | a full task queue can drop a rule (c) verdict without a trace | needs three excursions within ~12 ticks, never seen; authority is unaffected |
  | R10 | a platform-fault tick also suppresses blame for V2–V4 | follows the written rule ("nothing is blamed in that tick"); an invalid output is still never applied |
  | R16 | frequent triggers can postpone black box dumps | needs a model crash-looping for a long time; the ring keeps the data |
  | R17 | the hang-kill request is sent once per streak | partly mitigated: requests are now also resolved by version |
  | R18 | the supervisor's own reconnection state is counted as the model's timeout | inflates counters only; no model output is applied |
  | R19 | the size of a shared memory object is not checked when it is mapped | partly fixed (`O_NOFOLLOW`, checked spawn attributes); the start order guarantees the size |

## Repository layout

| Path | What |
| --- | --- |
| `common/` | `params.json` (the single source of parameters), the cart-pole dynamics shared by the plant and the twin, rules, headers |
| `target/` | the QNX processes (`plant_sim`, `supervisor`, `ctrl_safe`, `ctrl_ai`, `model_mgr`, `actuator_drv`, `blackbox`, `telemetry`), `target/lib`, tools, on-target scripts |
| `host/` | Python: LQR design, model training and export, dashboard, black box verifier, trace tools |
| `image/` | the QNX image: options, security policy, boot snippet |
| `scripts/` | the non-interactive scripts behind the Makefile |
| `tests/` | host unit tests |
| `docs/` | [architecture](docs/ARCHITECTURE.md), [MISRA deviations](docs/MISRA_DEVIATIONS.md), [evidence](docs/evidence/) |

## License

Apache-2.0, see [LICENSE](LICENSE).
