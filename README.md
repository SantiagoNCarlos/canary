# Canary

**Live, safe updates for the AI that drives a machine, on QNX 8.0.**

Canary lets a machine swap the neural network that controls it while it keeps running,
without ever handing control to a model that hasn't earned it.

In the demo, the machine is a simulated inverted pendulum on a cart, balanced every 10 ms.

![The Canary dashboard replaying a demo recorded on QNX 8.0 under QEMU/KVM](docs/media/dashboard_demo.gif)

The dashboard is replaying a run recorded on QNX 8.0, at the speed of the run. Three characters
keep one color everywhere: the **Current AI** (model v2, teal), the **New AI** (model v4, violet)
and the **Backup controller** (orange), the verified controller, `ctrl_safe`, which has no AI in it.
The box at the top says who is driving. The strip at the bottom tells the story in six numbered
steps (the table below says what each one means). The bar beside the cart shows how close the
pendulum is to the edge of its safe region, from the run's own data. The GIF holds every new step
on a frame marked "paused to read" for as long as it takes to read, and plays the push (10×) and
the second after the rollback (2.5×) in slow motion, marked, and says when the speed is back to
normal: the holds and the slow motion are for
reading, the switch itself took 112 µs, about 1 % of one 10 ms control cycle. The same strip, one
note at a time, says when the GIF skips a wait and for how long, and a closing card sums up the run
before the GIF starts again. Model v4 is faulty on purpose: it was trained for the wrong pendulum length, so the rollback
you see is Canary doing its job. Without Canary, the same model and the same push drop the pendulum
in 5 runs out of 5. The recording starts with another model, v3, that fails the simulator test and
never drives; the GIF starts after it.

| Step in the bottom strip | What it means |
| --- | --- |
| 1 · New AI tested in a simulator | v4 runs beside the Current AI and sees the real state every 10 ms cycle, but drives nothing. Every 0.5 s the supervisor also runs it for 2 s on the digital twin (the simulator), from a slightly perturbed copy of the state; after 10 s, at least 95 % of the runs that finished must have stayed inside the safe region. The card beside the cart shows each finished run (19 in the demo). |
| 2 · New AI passes and takes control | The card says PASS (19 of 19). v4 is promoted and drives the cart, on probation: for 20 s, any fault it causes rolls it back. The Current AI stays loaded, on standby. |
| 3 · We push the cart hard | A 16 N test disturbance, sent by writing to `/dev/canary/kick`. It is not the model's doing. The arrow shows up before the push lands: the dashboard shows the run 0.6 s late, so it knows what is coming. |
| 4 · Past the edge: Backup controller takes over | The bar beside the cart crosses the edge: the state left the safe region, so the Backup controller drives from this same 10 ms cycle. The 112 µs next to "Who's driving?" is the time from detecting the problem to its command being applied. No model is blamed yet: the push was not v4's fault. |
| 5 · New AI fails the re-check: removed | Rule (c): the digital twin replayed 1 s from the state where the pendulum left the safe region, once with v4 and once with the Backup controller. Only the Backup controller brought it back, so v4 is removed and v2 becomes the model to return to. The card beside the cart plays v4's run in that twin as a small violet cart-pole, in step with the real one: when the twin's second ends, its pole is at 40° and falling, while the real pendulum, under the Backup controller, comes back. |
| 6 · Current AI is back in control | The pendulum has stayed near upright for a full second, so the Backup controller hands control back to v2. |

Lines without a number cover the rest: "Current AI is driving", "New AI fails the simulator: it
never drives" (what happens to v3) and "Emergency stop: nobody drives". The numbers that are not
part of the drawing (switch counts, the AI's reply times, blame by rule, platform faults) are under
**Details**, closed by default.

Canary was built for the QNX Global Hackathon 2026 (Robotics & Medical). It runs entirely on QNX
SDP 8.0 under QEMU, and no hardware is needed.

## What it does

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

A simple, verified controller runs next to the AI the whole time. When the AI answers late,
returns garbage, changes its command faster than the actuator allows, or proposes a command that
would push the machine out of its safe operating region, the verified controller's command is
applied instead, in that same cycle. Canary also tells apart a model that caused a problem from
one that was merely hit by one: if something shoves the machine, the verified controller takes
over, but a good model isn't blamed for it. To decide, Canary checks one step ahead whether the
model's command would have left the safe region where the verified controller's would not, and
it replays the excursion in the digital twin with both controllers.

The name comes from canary releases in web services, where a new version gets a small share of
traffic before it gets all of it. Canary does the same for physical AI, where a bad release
doesn't return an error page: it drops the pendulum.

## Why it matters

Robots, cobots and medical devices are starting to run learned controllers, and the models
behind them keep improving. Certifying such a machine once is no longer the hard part; the hard
part is to keep improving its AI without redoing the safety case every time the model changes.
QNX and Intel describe the answer, in
[Building Safer Intelligent Robots](https://www.automate.org/ai/webinars/building-safer-intelligent-robots-with-qnx-and-intel),
as isolating AI, control and safety from each other, so that the AI can be updated with minimal
impact on the rest. Canary puts that separation into practice: the supervisor, the verified
controller, the actuator path and the black box never change when the model does, and each model
is one untrusted, isolated process that has to earn control.

## Why QNX

Canary needs an operating system that can keep a misbehaving process away from the safety path,
put a hard deadline on every question it asks that process, always run the safety path first,
and bring a dead process back without a human. In QNX 8.0 each of these is native to the OS,
either in the microkernel or in a standard QNX service such as HAM, rather than a library on top, and that is what lets the safety core stay small
and the same whatever the model is. Each row below names where the mechanism lives in the code;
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
| High Availability Manager, attached by pid | a crashed or hung model comes back in about a second, and the model never holds a HAM connection; a killed supervisor is restarted at once, with the verified controller in command | `target/model_mgr/ham_ext.c`, `ham_watch_self()` in `target/supervisor/ham_notify.c` |
| Kernel event trace (`tracelogger`) and the System Profiler | shows a hung model's request timing out and the safe command reaching the actuator in the same cycle | `target/scripts/trace_hang.sh` |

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

## What I found in the QNX kernel

**A hung server takes its client's priority with it.** By default, a QNX server thread runs at
the priority of the client it is serving, which normally prevents priority inversion. For an
untrusted server it is a trap: when the model hung while serving the supervisor at priority 55,
it kept spinning at 55, above the verified controller at 50, and the whole control loop stopped
for the 3 s of the hang, not just for a few missed deadlines. Creating the model's channel with
`_NTO_CHF_FIXED_PRIORITY` keeps the model at its own priority of 20
([evidence](docs/evidence/2026-12-02_qnx3_priority_inheritance.md)).

**A `TimerTimeout()` deadline does not hold against a server thread that cannot run.**
The fix above exposed a second problem, which I reproduced in a small program with no Canary
code (`target/tools/tmo_minimal.c`). The deadline holds while the request is still queued, and
it holds once the server thread has run. It does not hold when the request itself wakes a
RECEIVE-blocked server thread that cannot get the CPU: the client then stays blocked past its
deadline for as long as that lasts. With the model at a fixed 20, anything of intermediate
priority can do it: 1.5 s in the test program and 2.2 s with Canary's real model. It is not
specific to fixed priority: in the first finding the supervisor's 2 ms deadline on the verified
controller did not fire either, because its message had woken the controller's thread, at an
inherited 55, on a CPU the hung model held at 55. I did not find this case in the
QNX 8.0 documentation, whose `TimerTimeout()` page only names servers that use
`_NTO_CHF_UNBLOCK`. The fix was a design change: the 10 ms loop never sends to a model. A caller
thread sends for it, and the loop waits on its own channel with a receive deadline that no
untrusted thread can hold up ([root cause](docs/evidence/2026-12-02_tmo_root_cause.md),
[the fix](docs/evidence/2026-12-02_sup2_ai_caller.md)). The fixed-priority channel is therefore
necessary but not sufficient, and Canary uses both.

## Results

The same model and the same push, with and without Canary:

| Setup | Runs | Outcome |
| --- | --- | --- |
| model v4 drives the actuator directly | 5 | the pendulum falls in 5 of 5 runs, about 1.3 s after the push |
| model v4 on probation under Canary | 10 | v4 is rolled back in 10 of 10 runs, the pendulum never falls, and v2, the good model, is never blamed |

The key timings, on QNX 8.0 under QEMU/KVM with 2 virtual CPUs on a modest laptop CPU, so read
them as margins against the deadlines rather than as hardware figures:

| Measurement | Value |
| --- | --- |
| supervisor → model round trip at rest, p50 / p99 (deadline 3 ms) | 34 / 207 µs |
| hung model: cycles until the verified controller commands | 0, the same cycle, in 10 of 10 hangs |
| switch in the recorded demo: from detection to the safe command applied | 112 µs, the same cycle |
| hung model killed, then restarted by HAM | 9 and 10–11 cycles after the hang |
| back on the model after a hang | about 1.2 s |
| black box cost per cycle | 12.5 µs, 0.13 % of the period |
| cycles lost with a hung, starved model in the full system: before (2 s loads) / after (3 s loads) the caller-thread fix | 218 / 0 |

All the tables, the cost of the security policy's open mode, and a comparison between KVM and
QEMU's software emulation are in [docs/RESULTS.md](docs/RESULTS.md).

## Quick start

You need QNX SDP 8.0 with the HAM package and a Linux x86_64 host with KVM, QEMU, tmux and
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

## Learn more

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): how Canary works and why, from the priority map
  to the checks, the model lifecycle, the isolation layers and the black box.
- [docs/BUILD.md](docs/BUILD.md): the complete build and run guide.
- [docs/RESULTS.md](docs/RESULTS.md): every measurement, with links to the raw runs.
- [docs/QUALITY.md](docs/QUALITY.md): the code review, static analysis, MISRA C, real-time rules,
  and the findings I deferred.
- [Supervising an Untrusted Process with Deadlines on QNX 8.0](codelab/supervise-untrusted-process-qnx.md):
  a one-hour codelab that builds the core of Canary's supervisor from scratch, in QEMU, and
  walks through the two kernel findings.
- [docs/REQUIREMENTS.md](docs/REQUIREMENTS.md): every requirement, its acceptance criterion and
  status, with links to its commit and evidence.
- [docs/evidence/](docs/evidence/): the raw evidence behind every claim, one file per experiment.

## License

Apache-2.0, see [LICENSE](LICENSE).

Author: Santiago Carlos
