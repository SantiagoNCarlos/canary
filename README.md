# Canary

**Update the AI that drives a machine while the machine keeps running, safely. Built on QNX 8.0.**

Learned controllers keep getting better, but stopping a machine to retest and recertify it for
every new model does not scale. Canary makes the update itself safe. A new model has to earn control
in a digital twin and then drives on probation. The moment the machine leaves its safe region, a
simple controller with no AI in it takes over, in that same 10 ms cycle; a model found at fault is
then removed, in the demo 50 ms later. The safety core never changes when the model does.

**Video (under 3 min):** https://youtu.be/iizyrHw8tvk

![The Canary dashboard replaying a demo recorded on QNX 8.0 under QEMU/KVM](docs/media/dashboard_demo.gif)

<sub>A run recorded on QNX 8.0 under QEMU/KVM, replayed by Canary's dashboard. The cart-pole is
simulated; the supervisor, the controllers and the AI models are real QNX processes. The GIF pauses
on each new step so you can read it, slows down around the push, and skips the waits in between;
the switch itself took 112 µs.</sub>

## At a glance

| Number | What it measures |
| --- | --- |
| **112 µs** | in the recorded demo, from spotting the problem to the verified controller's command being applied, inside the same 10 ms control cycle (1.1 % of it) |
| **same cycle** | when a model hangs instead: its 3 ms deadline catches it, and the safe command still lands in that cycle, in 10 of 10 hangs |
| **0 falls in 32 runs** | a faulty model on probation was caught and rolled back in all 32 runs of the latest regression; without Canary, the same model and the same push drop the pendulum in 5 runs out of 5 |
| **0 control cycles lost** | when a hung model is starved of CPU, against 402 in the same controlled test before the fix for [the second QNX pitfall](#two-qnx-pitfalls-and-how-canary-handles-them) ([details](docs/RESULTS.md#the-priority-inheritance-trap-and-the-deadline-fix)) |
| **about 0.1 s** | until a hung model is restarted by the QNX High Availability Manager (10 to 11 cycles after it hung). It drives again about 1.2 s after the hang, once it has given 1 s of valid outputs |
| **2 QNX pitfalls** | for anyone who supervises an untrusted process, hit while building Canary and handled in its design; I did not find the second one in the QNX 8.0 documentation |

![Pole angle after the same 16 N push: without Canary v4 drops the pendulum in 1.36 s; with Canary it peaks at 15 degrees and comes back upright](docs/media/fig_with_without.png)

<sub>One recorded run of each, on QNX 8.0 under QEMU/KVM, with the same model v4 and the same 16 N,
100 ms push: without Canary (2026-12-02) and with it (2026-12-13, the run in the GIF; the strip
shows who drives, ending with v2 after the rollback). Across all
runs: 5 falls of 5 without, 0 of 32 with. Data: `docs/evidence/2026-12-02_nocanary_demo.log`,
`docs/evidence/2026-12-13_demo_kvm.log`. Script: `host/docs_figures.py`.</sub>

Canary was built for the QNX Global Hackathon 2026 (Robotics & Medical). It runs entirely on QNX
SDP 8.0 under QEMU, and no hardware is needed.

## The demo in six steps

The machine is a simulated inverted pendulum on a cart, balanced every 10 ms. Three characters keep
one color everywhere:

| On the dashboard | In the code and the rest of the docs |
| --- | --- |
| **Current AI** (teal) | the active model, v2, a good one |
| **New AI** (violet) | the candidate model, v4. It is faulty on purpose: it was trained for the wrong pendulum length, so the rollback you see is Canary doing its job |
| **Backup controller** (orange) | the verified controller, `ctrl_safe`: a classical LQR (linear-quadratic regulator) controller with no AI in it. "Verified" means its recovery region was checked in simulation: from anywhere inside it, within its force limit, it brings the pendulum back |

| Step | What happens |
| --- | --- |
| 1 · New AI tested in a simulator | v4 runs in shadow beside the Current AI. It sees the real state every 10 ms but drives nothing. Every 0.5 s the supervisor also runs it for 2 s in the digital twin, from a slightly perturbed copy of the state. After 10 s, at least 95 % of the finished runs must have stayed inside the safe region. |
| 2 · New AI passes and takes control | 19 runs of 19 stayed safe, so v4 is promoted and drives, on probation: for 20 s, any fault it causes rolls it back. The Current AI stays loaded on standby. |
| 3 · We push the cart hard | A 16 N test push, sent by writing to `/dev/canary/kick`. It is not the model's doing. |
| 4 · Past the edge: Backup controller takes over | The state leaves the safe region, and the Backup controller drives from that same 10 ms cycle, 112 µs after the problem was spotted. No model is blamed yet: the push was not v4's fault. |
| 5 · New AI fails the re-check: removed | The digital twin replays 1 s from the moment the pendulum left the safe region, once with v4 and once with the Backup controller. Only the Backup controller brings it back, so v4 is removed, 50 ms after the switch: a model is judged on whether it could have recovered from the push, not on the push itself. |
| 6 · Current AI is back in control | Once the pendulum has stayed near upright for a full second, the Backup controller hands control back to v2. |

Three moments, up close:

<p align="center"><img src="docs/media/demo_step4_switch.png" width="760" alt="Step 4: the Backup controller drives; 112 µs to take control, 1.1 % of one 10 ms control cycle"></p>

| Step 2: the simulator gate | Step 5: the re-check |
| --- | --- |
| <img src="docs/media/demo_step2_simulator_gate.png" width="300" alt="The New AI's test in the simulator: 19 of 19 runs stayed safe, PASS"> | <img src="docs/media/demo_step5_recheck.png" width="520" alt="Left, the real cart-pole recovering under the Backup controller; right, the New AI's replay in the twin, at 40 degrees and falling"> |
| 19 short runs in the digital twin, all of them safe: the New AI earns control. | The real pendulum (left) recovers under the Backup controller. In the twin, the New AI would have let it fall: 40° and falling after 1 s. |

## How it works

Picture a machine whose motion controller is a neural network. Your team trains a better
version and wants to ship it. Today that usually means stopping the machine, retesting it, and
reopening the safety case. With Canary, you copy the new model onto the running system and
deploy it with one command. From there it goes through four gates on its own:

1. **Shadow.** Every 10 ms the new model sees the real state and computes a command, but none
   of its commands reach the actuator. Every half second, Canary also runs it for two seconds in
   a digital twin, starting from a slightly perturbed copy of the current state.
2. **Promotion.** If it causes no fault for 10 seconds and keeps the twin inside the safe region
   in at least 95 % of those runs, it takes control. The previous model stays loaded as a hot
   standby.
3. **Probation.** For the next 20 seconds, any fault the new model causes rolls it back: the
   verified controller takes over within the same 10 ms cycle, and the previous model becomes
   the active one again.
4. **Stable.** Otherwise, the new model becomes the normal one.

```mermaid
stateDiagram-v2
    direction LR
    state "Rolled back: the previous model is active again" as RolledBack
    [*] --> Shadow: deploy
    Shadow --> Probation: promotion
    Shadow --> Rejected: fault, or twin below 95 %
    Probation --> Stable: 20 s without a fault
    Probation --> RolledBack: fault
```

A simple controller with no AI in it, the verified controller, runs next to the AI the whole time. When the AI answers late,
returns garbage, changes its command faster than the actuator allows, or proposes a command that
would push the machine out of its safe operating region, the verified controller's command is
applied instead, in that same cycle. Canary also tells apart a model that caused a problem from
one that was merely hit by one: if something shoves the machine, the verified controller takes
over, but a good model isn't blamed for it. To decide, Canary checks one step ahead whether the
model's command would have left the safe region where the verified controller's would not, and
it replays the excursion in the digital twin with both controllers.

The safe fallback itself is the classic Simplex pattern: a trusted, simple controller beside an
untrusted, capable one. What Canary adds is the model's lifecycle around it (shadow, the twin's
gate, probation and rollback), blame that tells a faulty model from a disturbance, and the
isolation and deadline handling that QNX makes native.

The processes, and what each one trusts:

```mermaid
flowchart TB
    subgraph models["Untrusted models: unprivileged, priority 20, confined by secpol"]
        direction LR
        cur["ctrl_ai · active model"]
        new["ctrl_ai · model in shadow"]
    end
    subgraph core["Trusted safety core: never changes when the model does"]
        direction LR
        safe["ctrl_safe (50)<br/>verified LQR, no AI"]
        sup["supervisor<br/>10 ms loop 55 · AI callers 54 · eval 25"]
        act["actuator_drv (58)<br/>the only path to the actuator"]
        mm["model_mgr (30)<br/>/dev/canary, spawns models"]
        bb["blackbox (40)<br/>hash-chained flight recorder"]
    end
    plant[("plant_sim (60)<br/>stands in for the physical cart-pole")]
    sup -- "u? 3 ms deadline" --> cur
    sup -. "shadow, twin runs" .-> new
    sup -- "u_safe? 2 ms deadline" --> safe
    sup -- "the chosen force, 2 ms deadline" --> act
    act --> plant
    plant -. "state (shared memory)" .-> sup
    sup -. "record ring (shared memory)" .-> bb
    mm -- "spawn, kill" --> models
    mm -- "deploy, rollback" --> sup
    ham(["QNX HAM: restarts a dead model or supervisor"]) -.-> models
    classDef safe fill:#fff7ed,stroke:#ea580c,stroke-width:2px,color:#1b2330
    classDef cur fill:#f0fdfa,stroke:#0d9488,stroke-width:2px,color:#1b2330
    classDef new fill:#f5f3ff,stroke:#7c3aed,stroke-width:2px,color:#1b2330
    classDef core fill:#ffffff,stroke:#1b2330,color:#1b2330
    classDef ext fill:#f3f4f6,stroke:#9ca3af,color:#1b2330
    class safe safe
    class cur cur
    class new new
    class sup,act,mm,bb core
    class ham,plant ext
    style core fill:#fafafa,stroke:#1b2330,color:#1b2330
    style models fill:#faf5ff,stroke:#7c3aed,stroke-dasharray:5 5,color:#1b2330
```

<sub>Solid arrows are messages, dotted ones mostly shared memory; the full legend and the 10 ms tick
are in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md). Not drawn: `telemetry`, which sends the
supervisor's metrics over UDP to the dashboard.</sub>

The name comes from canary releases in web services, where a new version gets a small share of
traffic before it gets all of it. Canary does the same for physical AI, where a bad release
doesn't return an error page: it drops the pendulum.

## Why it matters

Robots, cobots and medical devices are starting to run learned controllers, and the models
behind them keep improving. Certifying such a machine once is hard enough; redoing the safety
case every time its model changes is not practical.
QNX and Intel describe the answer, in
[Building Safer Intelligent Robots](https://www.automate.org/ai/webinars/building-safer-intelligent-robots-with-qnx-and-intel),
as isolating AI, control and safety from each other, so that the AI can be updated with minimal
impact on the rest. Canary puts that separation into practice: the supervisor, the verified
controller, the actuator path and the black box never change when the model does, and each model
is one untrusted, isolated process that has to earn control.

## Why QNX

Canary needs an operating system that can keep a misbehaving process away from the safety path,
put a hard deadline on every question it asks that process, always run the safety path first,
and bring a dead process back without a human. In QNX 8.0 each of these is native to the OS, in
the microkernel or in a standard QNX service such as HAM, not a library on top. That is what lets
the safety core stay small, and the same whatever the model is. Each row below names where the mechanism lives in the code;
[BUILD.md](docs/BUILD.md#see-each-qnx-feature-at-work) gives a command or test that shows each one
at work.

| QNX mechanism | What it does for Canary | Where |
| --- | --- | --- |
| Microkernel process isolation | each model version is its own process, so a crash or a bug cannot touch the supervisor's memory, and a new model is one more process, not a rebuild | `target/ctrl_ai/`, `spawn_instance()` in `target/model_mgr/main.c` |
| `SCHED_FIFO` priorities and the unprivileged priority ceiling (`procnto -P 21`) | the safety path always preempts the AI, and an unprivileged model cannot raise itself above priority 20 | `target/lib/rt.c`, `image/local/` |
| Synchronous message passing (`MsgSend`, `MsgReceive`, `MsgReply`, `name_attach`) | one bounded request and reply per cycle between the supervisor, the controllers and the actuator | `target/lib/ipc.c` (`name_attach`, the send), and the `MsgReceive` loop in each server's `main.c` |
| `TimerTimeout()` on every send | a slow or hung model is caught in the same cycle | `ipc_send_deadline()` in `target/lib/ipc.c` |
| `_NTO_CHF_FIXED_PRIORITY` | a hung model stays at its own low priority instead of inheriting the supervisor's, and `/dev/canary` is served at `model_mgr`'s own 30, above the models, whoever writes to it | `ipc_server_attach()` in `target/lib/ipc.c`, `main()` in `target/model_mgr/main.c` |
| Caller threads, pulses and a receive deadline on the loop's own channel | the 10 ms loop never blocks on an untrusted process | `target/supervisor/ai_call.c` |
| Resource manager (`resmgr_attach`, `iofunc_*`) | the whole model lifecycle from a shell, under `/dev/canary` | `target/model_mgr/main.c` |
| `posix_spawn()` with credentials, scheduling and a security type | each model starts unprivileged, at its priority and in its security type; it never runs as root | `spawn_instance()` in `target/model_mgr/main.c` |
| Security policies (secpol) | a model may connect only to the system logger and the disk driver; the kernel refuses and logs a connection to the actuator | `image/secpol/canary.pol` |
| High Availability Manager, attached by pid | a crashed or hung model is restarted without a human (a hung one 10 to 11 cycles after it hung), and the model never holds a HAM connection; a killed supervisor is restarted at once, with the verified controller in command | `target/model_mgr/ham_ext.c`, `ham_watch_self()` in `target/supervisor/ham_notify.c` |
| Kernel event trace (`tracelogger`) | shows a hung model's request timing out and the safe command reaching the actuator in the same cycle | `target/scripts/trace_hang.sh` |

<details>
<summary>Eleven more QNX mechanisms Canary uses</summary>

| QNX mechanism | What it does for Canary | Where |
| --- | --- | --- |
| Absolute periodic pulse timer | a 100 Hz cycle without busy waiting, against which the supervisor measures its own lateness so that a late platform is never blamed on a model | `rt_periodic_pulse_timer_abs()` in `target/lib/rt.c` |
| Channels without `_NTO_CHF_UNBLOCK`, and a watchdog | `TimerTimeout()` cannot release a client from a server that sets this flag and ignores unblock pulses, so a model that does is killed within about a second | `target/supervisor/eval.c`, `hang_killer()` in `target/model_mgr/main.c` |
| Pulses between threads (`MsgSendPulse`) on fixed-priority channels | the 10 ms loop wakes its slower evaluation thread without blocking or sharing a lock with it. That channel is not private, because HAM's death pulses arrive on it too; the caller threads' channels are private | `eval_start()` in `target/supervisor/eval.c`, `ai_call_start()` in `target/supervisor/ai_call.c` |
| Shared memory (`shm_open`, `mmap`) with a lock-free seqlock | readers never block the 100 Hz writers | `common/canary_shm.h` |
| Abilities and limits (`procmgr_ability` deny and lock, `setrlimit`) | the model cannot regain root, map physical memory, spawn processes or open files | `target/ctrl_ai/isolate.c` |
| `ConnectClientInfo()` on every message | trusted servers obey messages from root only, on any image, with or without a policy | `ipc_client_ok()` in `target/lib/ipc.c` |
| HAM notify pulses on another process's entity | the supervisor learns of a model's death by pulse and reconnects by itself | `target/supervisor/ham_notify.c` |
| `ConnectServerInfo()` | finds the process behind a model's name, even after HAM restarted it under a new pid | `instance_pid()` in `target/model_mgr/main.c` |
| slog2 | logging from inside the real-time loop without blocking I/O | `target/lib/log.c` |
| Image customization with `mkqnximage` | the image carries the priority ceiling, the model's user, the security policy and an optional autostart | `scripts/mkimage.sh`, `image/` |
| `on -C` and `on -p` | CPU pinning and priorities for the kernel experiments below | `test_qnx3_inherit.sh`, `test_tmo_starved.sh` |

</details>

## Two QNX pitfalls, and how Canary handles them

Building Canary ran into two kernel behaviors that matter to anyone who supervises an untrusted
process on QNX. The first is QNX's documented default, which only becomes a trap when the server is
untrusted; I did not find the second in the QNX 8.0 documentation. The
[codelab](https://santiagoncarlos.github.io/canary/supervise-untrusted-process-qnx/) reproduces both with small programs on a
plain QNX image, then fixes them the way Canary does.

**1. A hung server takes its client's priority with it.** By default, a QNX server thread runs at
the priority of the client it is serving, which normally prevents priority inversion. For an
untrusted server it is a trap: when the model hung while serving the supervisor at priority 55,
it kept spinning at 55, above the verified controller at 50, and the whole control loop stopped
for the 3 s of the hang, not just for a few missed deadlines. Creating the model's channel with
`_NTO_CHF_FIXED_PRIORITY` keeps the model at its own priority of 20
([evidence](docs/evidence/2026-12-02_qnx3_priority_inheritance.md)).

**2. A `TimerTimeout()` deadline does not hold against a server thread that cannot run.**
The fix above exposed a second problem, which I reproduced in a small program with no Canary code
(`target/tools/tmo_minimal.c`). A kernel timeout on a `MsgSend()` normally fires on time. But when
the request wakes a server thread that then cannot get the CPU, the client stays blocked past its
deadline for as long as that lasts: 1.5 s in the test program and 2.2 s with Canary's real model,
against a 3 ms deadline. The `TimerTimeout()` page of the QNX 8.0 documentation only names servers
that use `_NTO_CHF_UNBLOCK`. [RESULTS.md](docs/RESULTS.md#the-priority-inheritance-trap-and-the-deadline-fix)
has each case.

The fix was a design change: the 10 ms loop never sends to a model. A caller
thread sends for it, and the loop waits on its own channel with a receive deadline that no
untrusted thread can hold up ([root cause](docs/evidence/2026-12-02_tmo_root_cause.md),
[the fix](docs/evidence/2026-12-02_sup2_ai_caller.md)). The fixed-priority channel is therefore
necessary but not sufficient, and Canary uses both.

## Results

The same model and the same push, with and without Canary:

| Setup | Runs | Outcome |
| --- | --- | --- |
| model v4 drives the actuator directly | 5 | the pendulum falls in 5 of 5 runs, about 1.3 s after the push |
| model v4 on probation under Canary, the demo sequence (`rec_demo`) run 10 times | 10 | v4 is rolled back in 10 of 10 runs, the pendulum never falls, and v2, the good model, is never blamed |
| the same, across the whole latest regression (these 10 included) | 32 | rolled back in 32 of 32, the pendulum never falls, v2 never blamed |

The key timings, on QNX 8.0 under QEMU/KVM with 2 virtual CPUs on a modest laptop CPU, so read
them as margins against the deadlines rather than as hardware figures:

| Measurement | Value |
| --- | --- |
| supervisor → model round trip at rest, median / 99th percentile (deadline 3 ms) | 34 / 207 µs |
| hung model: cycles until the verified controller commands | 0, the same cycle, in 10 of 10 hangs |
| switch in the recorded demo: from detection to the safe command applied | 112 µs, the same cycle |
| hung model killed, then restarted by HAM | 9 and 10–11 cycles after the hang |
| back on the model after a hang | about 1.2 s |
| black box cost per cycle | 12.5 µs, 0.13 % of the period |
| cycles lost with a hung, starved model in the full system: before (2 s loads) / after (3 s loads) the caller-thread fix | 218 / 0 |

All the tables, the cost of the security policy's open mode, and a comparison between KVM and
QEMU's software emulation are in [docs/RESULTS.md](docs/RESULTS.md).

## Limits

- **No hardware yet.** Every number comes from QNX 8.0 in QEMU, so read the timings as margins
  against the deadlines, not as hardware figures. The `hw` platform profile (200 µs) still has to
  be validated on a real machine.
- **The security policy runs in open mode.** The QNX security policy (secpol) confines the model,
  but in open mode the system is still learning the rest of the policy by watching the kernel
  trace. That costs an occasional late cycle near a process start, which the supervisor counts as a
  platform fault (a cycle the platform itself made late) and blames on no model. The production path, a
  secure-mode image with a complete policy, is not built.
- **A stuck supervisor is not covered.** HAM restarts a supervisor that dies, but not one that is
  alive and stuck. On a real machine, that is the job of an actuator controller with its own
  watchdog, which is not built.
- **A hostile model could game its tests.** A model can tell the twin's requests from real ones, so
  it could behave only while it is being evaluated (finding R6 of the code review, deferred; see
  [QUALITY.md](docs/QUALITY.md#deferred-review-findings)). The per-cycle
  checks still judge every command it sends while it drives.
- **The twin is a perfect copy of this plant.** The simulated plant and the supervisor's digital
  twin share the same dynamics code, so the shadow tests, the re-check and the one-step check all
  judge against an exact model. A real machine needs a twin with a measured error bound, and
  margins sized to it.

[ARCHITECTURE.md](docs/ARCHITECTURE.md#known-limits) has the details of each.

## Quick start

> [!TIP]
> **Just want to watch it?** The recorded demo plays in the dashboard with nothing but Python 3,
> no QNX needed:
>
> ```sh
> python3 host/dashboard/dashboard.py --replay docs/evidence/2026-12-13_demo_kvm.log
> # then open http://localhost:8080
> ```

**To run it for real**, you need QNX SDP 8.0 with the HAM package and a Linux x86_64 host with KVM, QEMU, tmux and
Python 3. Add the `qnx-kvm` ssh alias shown in [docs/BUILD.md](docs/BUILD.md), then:

```sh
source ~/qnx800/qnxsdp-env.sh
make target models test      # QNX binaries, demo models, host unit tests
make image                   # the QNX 8.0 image, into ~/canary-image
SRC=~/canary-image/output tmux new -d -s qemu-kvm scripts/kvm/boot-kvm.sh
AUTOSTART=1 make deploy      # copy to the target and verify every file
make secpol                  # install the security policy, then restart QEMU:
tmux kill-session -t qemu-kvm
SRC=~/canary-image/output tmux new -d -s qemu-kvm scripts/kvm/boot-kvm.sh
make demo                    # the demo sequence, checked step by step
python3 host/dashboard/dashboard.py    # then open http://localhost:8080
```

The full guide in [docs/BUILD.md](docs/BUILD.md) covers each step, the dashboard on another
machine, driving the system by hand through `/dev/canary`, macOS with QEMU TCG, and the tests.

## Where to go next

| If you want to… | Read |
| --- | --- |
| see the evidence behind every number | [docs/RESULTS.md](docs/RESULTS.md), with links to the raw runs in [docs/evidence/](docs/evidence/), one file per experiment |
| understand how it works and why | [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): the priority map, one 10 ms tick, the checks and blame, the model lifecycle, isolation, availability and the black box |
| run it yourself | [docs/BUILD.md](docs/BUILD.md): from a clean clone to the demo, the dashboard, driving it by hand, and a command that shows each QNX feature at work |
| learn the technique on your own QEMU | [Supervising an Untrusted Process with Deadlines on QNX 8.0](https://santiagoncarlos.github.io/canary/supervise-untrusted-process-qnx/) ([source](codelab/README.md)), a one-hour codelab that builds the core of Canary's supervisor from scratch and walks through the two kernel findings |
| judge the engineering | [docs/QUALITY.md](docs/QUALITY.md) (code review, static analysis, MISRA C, real-time rules, deferred findings) and [docs/REQUIREMENTS.md](docs/REQUIREMENTS.md) (every requirement, its acceptance criterion and status, with its commit and evidence) |

## License

Apache-2.0, see [LICENSE](LICENSE).

Author: Santiago Carlos
