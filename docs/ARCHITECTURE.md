# Canary architecture

Canary lets an untrusted AI controller be replaced while the machine keeps running. The control
loop runs every 10 ms, and I call each 10 ms control cycle a tick. A new model first runs in
shadow, where it computes but its output is never applied. If it behaves, it is promoted and put
on probation, and if it misbehaves on probation it is rolled back to the previous model: in the
same tick when a per-tick check catches it, or a few ticks later when the digital twin's verdict
does. A verified LQR controller, `ctrl_safe`, is computed alongside the AI in every tick and
takes over whenever the AI cannot be trusted. Everything runs as separate QNX 8.0 processes, and
the demo plant is a simulated inverted pendulum on a cart.

The dashboard and the README's demo use plainer names for the same roles: the active model is the
**Current AI**, a model in shadow or on probation is the **New AI**, and `ctrl_safe` is the
**Backup controller**.

This document explains how Canary works and why it is built this way. Requirement IDs from
[REQUIREMENTS.md](REQUIREMENTS.md) appear in parentheses where they help to find the matching evidence. The measurements
are collected in [RESULTS.md](RESULTS.md), and the build steps in [BUILD.md](BUILD.md).

## Contents

1. [Why QNX](#why-qnx)
2. [Processes and priorities](#processes-and-priorities)
3. [One 10 ms tick](#one-10-ms-tick)
4. [The checks, authority and blame](#the-checks-authority-and-blame)
5. [Model states](#model-states)
6. [Deadlines against an untrusted server](#deadlines-against-an-untrusted-server)
7. [Isolation of the model](#isolation-of-the-model)
8. [Availability: HAM and the hang killer](#availability-ham-and-the-hang-killer)
9. [Fault injection, plant reset and switch timing](#fault-injection-plant-reset-and-switch-timing)
10. [Black box](#black-box)
11. [What guarantees what](#what-guarantees-what)
12. [Known limits](#known-limits)

## Why QNX

Canary needs five things from the operating system, and QNX 8.0 provides each of them as a native
mechanism:

| Need | QNX mechanism | Where in Canary |
| --- | --- | --- |
| A model must not be able to corrupt or stall the safety path | **Microkernel**: every driver, server and model is a separate process with its own address space, so a model is just one more process | one `ctrl_ai` process per model version |
| A request to a model must have a deadline, every tick | **Synchronous message passing** with a kernel timeout on the blocking call (`MsgSend` and `TimerTimeout`) | the supervisor's calls to `ctrl_safe`, the models and the actuator |
| The safety path must always run first | **Fixed-priority preemptive scheduling** (`SCHED_FIFO`), with per-channel control over priority inheritance and a priority ceiling for unprivileged processes | the priority map below |
| A crashed or hung model, or a dead supervisor, must come back without a human | **High Availability Manager** (HAM): death conditions, restart actions and notify pulses | `model_mgr`, the supervisor and `ham` |
| Operators and scripts need a simple control surface | **Resource managers**: a process serves a path, and `cat` and `echo` become the API | `/dev/canary/*` |

Security policies (secpol) and abilities add a sixth: the model may connect only to the services
it needs, and it cannot regain privileges.

## Processes and priorities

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

<sub>Solid arrows are messages (and, from `model_mgr`, process spawn and kill). Dotted arrows to
and from the supervisor are shared memory, except the shadow and twin calls, which are messages made
off the control path; while a model is on probation, the twin runs call the active model too. HAM
watches the supervisor as well as the models. Not drawn: `telemetry` (10) reads the supervisor's
metrics and sends them over UDP to the dashboard on the host.</sub>

### The priority map, and why

All Canary processes use `SCHED_FIFO`, where a higher number runs first. The values live in
`common/params.json` (`prio`), and each process sets its own priority at startup
(`rt_set_fifo()` in `target/lib/rt.c`).

| Priority | Thread | Why there |
| --- | --- | --- |
| 60 | `plant_sim` | It stands in for the physical world, and physics does not wait for software, so nothing in the system may delay it: its physics step runs on a timer pulse at 60. A command from the actuator is served at the sender's priority (55, inherited). On real hardware this process would not exist; the actuator and the sensors would. |
| 58 | `actuator_drv` | Its base priority, above the loop. It only works when the supervisor sends it a command, and its channel keeps QNX's default priority inheritance, so it serves that command, and forwards it to the plant, at the supervisor's 55; `pidin` shows it at 55. What makes the command reach the plant is that the supervisor waits for it, blocked on the send, so nothing at or below 55 can come in between. |
| 55 | supervisor, main thread | The decision module. It must run every 10 ms, above every controller it judges. |
| 54 | supervisor, AI caller threads (one per model slot) | They make the `MsgSend` to the models on the loop's behalf (see [deadlines](#deadlines-against-an-untrusted-server)). They sit just below the loop, so they never delay it, and above everything else, so a call goes out at once. |
| 50 | `ctrl_safe` | The verified LQR. Its answer is needed in every tick, so it must preempt anything that is not on the decision path. Its channel keeps QNX's default priority inheritance, so it serves the supervisor at 55. |
| 40 | `blackbox` | Saves windows of the ring to disk. It sits above the models and `model_mgr` so that a crash-looping model cannot postpone the dump of its own crash, and below the control path because a file write must never delay a tick. |
| 30 | `model_mgr` and its hang killer | Lifecycle work: spawning, HAM and `/dev/canary`. It sits above the models, so a busy model never delays a kill or a rollback, and below everything on the control path. The `/dev/canary` channel is created with `_NTO_CHF_FIXED_PRIORITY`, so a request written from a shell at 10 is still served at 30. |
| 25 | supervisor, eval thread | Slow work: shadow checks, digital-twin rollouts, the twin verdicts and reconnections. It runs below the control path, so twin work can never cost a tick, and above the models, so a model cannot starve its own evaluation. |
| 20 | `ctrl_ai` (every model) | Untrusted, and below everything on the control path. Its channel is created with `_NTO_CHF_FIXED_PRIORITY`, so it stays at 20 even while it serves a request from 54 or 55. The image's priority ceiling (`procnto -P 21`) makes 20 the highest priority any unprivileged process may take. |
| 15 | `ctrl_ai` while loading | A newly deployed model loads and warms up below the active model, and is raised to 20 when its shadow phase starts. |
| 10 | `telemetry` | Pure observation. It reads shared memory and sends UDP, and must never take time from anything else. |

Two system processes matter as well. QNX's own network stack, `io-sock`, runs at 21, below the
control path. `sshd` runs at 10, so a test that holds every CPU with a load above 10 also locks
out the shell; that is why every test load has a watchdog at 45 that kills it.

## One 10 ms tick

```mermaid
sequenceDiagram
    autonumber
    participant T as Timer
    participant S as Supervisor loop (55)
    participant Safe as ctrl_safe (50)
    participant C as AI caller thread (54)
    participant M as Model, ctrl_ai (20)
    participant A as actuator_drv (58)
    T->>S: periodic pulse, every 10 ms
    S->>S: read the plant state (shared memory)
    S->>Safe: MsgSend, 2 ms deadline
    Safe-->>S: u_safe
    S->>C: pulse: ask the model
    C->>M: MsgSend
    alt the model answers in time
        M-->>C: u_ai
        C-->>S: u_ai, on the loop's own channel
        S->>S: check u_ai against the rules, pick who commands
    else the model hangs
        Note over S,C: the loop's receive deadline (3 ms after the post) expires,<br/>and no untrusted thread can hold it up
        S->>S: u_safe commands this tick
    end
    S->>A: MsgSend the chosen force, 2 ms deadline
    S->>S: black box record, metrics, wake the eval thread
```

1. **Wake up.** A periodic timer pulse wakes the main thread. The timer runs on an absolute
   schedule, so the thread can measure how late it woke against the timer's own phase (see V1
   below).
2. **State.** The thread reads the plant state x = [cart position, cart speed, pole angle, pole
   angular speed] from shared memory through a seqlock. A failed read keeps the previous state.
3. **`u_safe`.** It asks `ctrl_safe` for a force with a 2 ms deadline, counted from the send. If
   that fails, it computes the same LQR law itself.
4. **`u_ai`.** It posts the request to the active model's caller thread by pulse, then waits on
   its own channel for the result until 3 ms after the post. This deadline is absolute, but it is
   counted from the post, which comes after `u_safe`, not from the start of the tick. The caller
   thread makes the `MsgSend` to `ctrl_ai`.
5. **Authority.** It checks `u_ai` against the rules below and decides who commands this tick. If
   the AI fails any check, `u_safe` is applied in this same tick.
6. **Blame.** It decides whether the failure counts against the model. On probation, a blamed
   failure rolls the model back immediately.
7. **Actuator.** It sends the chosen force to `actuator_drv` with a 2 ms deadline, counted from
   the send.
8. **Records.** It appends the black box record, publishes metrics and events in shared memory,
   and wakes the eval thread by pulse.

### How long a tick can take

Each deadline is counted from the moment its own call starts, so the three of them add up. On top
of that, the kernel processes a timeout only on a clock interrupt, once per clock period. `ClockPeriod()` on the KVM target
returns 1 ms, and the QNX 8.0 `TimerTimeout()` page says only that the timeout "occurs on a clock
tick" and that the timer "might actually expire later than the specified time". Over 10 hangs of
the active model, the 3 ms deadline fired after 3,872 to 4,010 µs, so I budget one clock period
on top of each deadline. Counted from the moment the tick was due, the worst case adds up like
this:

| Part of the tick | Worst case | Measured on KVM |
| --- | --- | --- |
| wake-up lateness still treated as a normal tick (`kvm` threshold) | 2.7 ms | 2.05 ms at most at rest |
| `ctrl_safe`: 2 ms deadline plus one clock period | 3 ms | 0.44 ms at most, never missed |
| model: 3 ms deadline plus one clock period | 4 ms | the timeout fired after 3.87 to 4.01 ms |
| actuator: 2 ms deadline plus one clock period | 3 ms | 0.59 ms at most, never missed |
| bookkeeping: state, checks, black box record, metrics | tens of µs | the black box record takes 12.5 µs on average |
| **total** | **about 12.7 ms** | **4.35 ms** from wake-up to the end of the tick (`loop_max_us`), during the 10 hangs |

The design therefore does not guarantee that every tick finishes within its 10 ms period. From
wake-up alone, the three deadlines and their clock stretch come to about 10 ms before any
bookkeeping, and a wake-up up to 2.7 ms late still counts as a normal tick on KVM. That worst case
needs both trusted servers, `ctrl_safe` and `actuator_drv`, to run out their deadlines in the same
tick as a hung model. Neither has missed a deadline in any run, and a trusted server that has died
returns `ESRCH` at once instead of using up its deadline, so it takes a trusted server that is
alive but stuck: a fault in the safety core, not in the model. A second gap is the reconnection to
a lost trusted server, whose `name_open()` has no deadline at all (review finding R7, listed in
[QUALITY.md](QUALITY.md#deferred-review-findings)).

What the design does guarantee is narrower and is the part that matters for an untrusted model.
The model can cost a tick at most its 3 ms deadline plus one clock period, whatever it does, and
in that same tick `u_safe` reaches the actuator about 4 ms after the tick's timer pulse; the kernel trace
below shows 3.94 ms.

The measurements agree. The longest tick body on KVM was 0.84 ms at rest (1.27 ms with the security
policy) and 4.35 ms during the 10 hangs, where the 3 ms deadline dominates. The supervisor counts a
period overrun when more than 15 ms pass between two wake-ups. There were none at rest and none
during the hangs without the security policy. With the policy in open mode there were 6 during the
hangs, all around HAM restarts; in those ticks the wake-up itself was up to 9.8 ms late (see [the
cost of open mode](#the-cost-of-open-mode-and-the-production-path)), and no tick body took more
than the 4.35 ms above. Under QEMU TCG the tick body reached 33 ms and there were 30 overruns in 5
minutes at rest, which is why KVM is the reference platform.

A tick that runs long, or starts late, does not lose the next one. The tick timer keeps firing and
delivers a pulse, and the QNX 8.0 `timer_getoverrun()` page states that "pulses are queued for a
process, so timer overruns occur only for signals". The next pulse is therefore already waiting,
and the next tick starts as soon as the late one ends. I see this in the counters: after a late
wake-up, the shortest gap between two wake-ups was 540 µs. After a long stall under TCG I also saw
the periodic timer settle on a later phase, which is why lateness is measured against the timer's
recent phase and not against a fixed schedule. That next tick measures its own lateness like any
other, and if it is past the platform threshold it is a platform fault, as described below. A
caller thread still stuck on the model is not sent a new request. The supervisor reports the
longest tick body (`loop_max_us`), the overruns, a histogram of wake-up lateness and the platform
faults in `/dev/canary/status`.

The timer is also armed with `TIMER_PRECISE`. QNX 8.0 accepts that flag but ignores it (the
"High-resolution timers" page of the programmer's guide), so the timer expires on a 1 ms clock
interrupt like every other timer. My lateness measurement does not depend on it, because it compares
each wake-up with the best wake-up of the last second.

### When the platform is late

Before it blames a model for a missed deadline, the supervisor asks whether it was on time
itself. It measures its own wake-up lateness every tick, and if that lateness, or the lateness of
the expired deadline, exceeds the platform profile's threshold, the tick is a **platform fault**.
Authority in such a tick is decided as usual, so a model that did not answer does not command,
but nothing is blamed. The thresholds live in `params.json` (`platform`) and were measured on
each platform rather than chosen:

| Profile | Threshold | Where it comes from |
| --- | --- | --- |
| `kvm` | 2,699 µs | QEMU/KVM, from the wake-up lateness measured at rest |
| `qemu` | 2,000 µs | QEMU TCG on a Mac |
| `hw` | 200 µs | real hardware, still to be validated with `timerlat` |

## The checks, authority and blame

V(x) = xᵀPx measures how far the state is from upright, with P taken from the LQR design. Two
sets are defined from it. **R, the recoverable set**, is V ≤ c_roa = 351, the largest level from
which the LQR, within its force limit, was shown in simulation to bring the pendulum back.
**E, the operating envelope**, is V ≤ c_max = 281 (80 % of c_roa) together with |angle| ≤ 0.35 rad
and |x| ≤ 2 m.

**Authority** follows the classic Simplex rule. Outside E, `ctrl_safe` always commands. Inside E,
the AI commands only if its output passes all the checks below. After any failure, control
returns to the AI only after 1 s of valid outputs close to upright (V < 20.5).

The hand-back is bumpless. "Valid" includes the rate check V3 against the applied command, so in
every one of those 100 ticks, the hand-back tick included, the AI's output is within `du_max`
(4 N) of the command `ctrl_safe` applied in the tick before. When control goes back to the AI, the
actuator therefore never jumps by more than the rate limit the AI itself is held to. I chose this
threshold over a ramp because it needs no new state, while a ramp would need a blend state with
its own timing.

**Blame** decides rejection in shadow and rollback on probation, and it counts only failures the
AI caused. There are three rules.

**Rule (a): the per-tick checks V1, V2 and V3.**

| Check | Fails when | Blamed | For instance |
| --- | --- | --- | --- |
| V1 deadline | the AI does not answer within 3 ms, or its process is gone | at once, unless the tick is a platform fault | a hung model is blamed in the same tick, but if the supervisor itself wakes 4 ms late, the AI's miss is not blamed |
| V2 range | the output is NaN, infinite or beyond ±10 N | always | a model outputs NaN |
| V3 rate | the output is more than 4 N away from the command applied in the previous tick, which is what the actuator would see | only if the AI's jump from its own previous output, applied or not, exceeds the LQR's own jump in that tick by more than 4 N; each controller is compared with itself | during a 16 N kick the LQR moves about 3.5 N per tick, so a model moving 5 N is not blamed and a model jumping 20 N is. In SAFE the AI's output is not applied, and a model is not blamed merely for differing from `ctrl_safe` |

**Rule (b): V4, the one-step check.** The supervisor predicts x one tick ahead with the plant
model, and V4 fails when the prediction with the AI's force leaves E. The model is blamed only if
the state was inside E and the prediction with `u_safe` would have stayed inside. When v4 is near
the edge of E after a kick and pushes the state out where the LQR would have held it, v4 is
blamed. When both forces leave E, because the kick had already thrown the state, it is not.

**Rule (c): the digital-twin verdict on an excursion.** When x leaves E, the eval thread runs two
1 s simulations from that state, one with the AI and one with the LQR. A run fails if it hits the
physical limits or ends outside R. The AI is guilty only if its run fails and the LQR's does not;
if both fail, the state was unrecoverable, and the excursion is logged as an incident. The verdict
arrives about 4 ticks later, and `ctrl_safe` is already in command by then. With the 16 N demo
kick and v4 in command, the LQR recovers in simulation and v4 does not, so v4 is found guilty and
rolled back.

![Pole angle in the digital twin over 1 s: v4 ends at 40 degrees and falling, the LQR at 6 degrees and recovering](media/fig_recheck.png)

<sub>Rule (c) in the recorded demo: the two twin runs from the state where the pendulum left E.
Data: `docs/evidence/2026-12-13_demo_kvm.twin.json` (rerun of the supervisor's twin code on the
black box state). Script: `host/docs_figures.py`.</sub>

Which of rules (b) and (c) catches v4 depends on timing, and both are correct. The tick is 10 ms
long, and the kick can start anywhere inside it. If a tick samples the state while it is still
inside E but close enough to the edge that v4's force would push it out, rule (b) catches v4
first. If the state crosses the edge between two ticks, the next tick finds it already outside
E, and rule (c) judges the excursion. The two happen within a few ticks of each other, and the
plant never falls. Over the latest regression on KVM, rule (c) caught v4 in 31 runs and rule (b)
in 1 ([evidence](evidence/2026-12-11_regression_verif2.md)).

## Model states

```mermaid
stateDiagram-v2
    direction LR
    state "Rolled back" as RolledBack
    state "Hot standby" as Standby
    [*] --> Shadow: deploy
    Shadow --> Rejected: blamed failure, or twin runs below 95 %
    Shadow --> Probation: 10 s window passed
    Probation --> Stable: 20 s, nothing blamed
    Probation --> RolledBack: blamed failure, or manual rollback
    Stable --> RolledBack: late rule (c) verdict (R5), or manual rollback
    Stable --> Standby: a newer model is promoted
    Standby --> Stable: the newer model is rolled back
    note right of RolledBack
        The standby is active again
        (ctrl_safe, if there is none)
    end note
```

**Deploy** starts with `echo .../v4.cnry > /dev/canary/deploy`. `model_mgr` checks the file's
format, sizes and CRC. The file must sit directly in the models directory, be owned by root, and
not be writable by group or others, so that nobody can swap it after validation. `model_mgr` then
spawns a `ctrl_ai` process at priority 15, warms it up until it gives 5 replies in a row within
the deadline, raises it to 20, and asks the supervisor to shadow it.

**Shadow.** In every tick, the shadow's output for the real state goes through the same checks,
without being applied. Every 0.5 s, a 2 s twin rollout from a slightly perturbed copy of the
state must stay in E. The model passes after 10 s if it has at least 10 rollouts, at least 95 % of
them good, and no blamed failure; any blamed failure rejects it at once.

**Promotion** swaps the active model between two ticks, and the old model stays connected as a
hot standby. A shadow is not promoted while the active model is still on probation, so the
standby is always a proven model (review finding R2). Nor is it promoted while its own twin
verdict is pending (R4) or while the state is outside E.

**Probation** lasts 20 s, and a blamed failure rolls back to the standby. Under rules (a) and (b)
the rollback happens in the same tick. Under rule (c) it happens in the tick the verdict arrives,
even if probation ended in the meantime (R5). An excursion that is not blamed, such as a kick a
good model handles, does not roll back.

A **manual rollback** is `echo 1 > /dev/canary/rollback`, and `cat /dev/canary/status` shows the
state at any time.

### A rollback, step by step

From the fault of a model on probation until the previous model drives again. `ctrl_safe`
computes `u_safe` in every tick, as in [One 10 ms tick](#one-10-ms-tick), so it is left out here.

```mermaid
sequenceDiagram
    autonumber
    participant S as Supervisor loop (55)
    participant New as New model, on probation (20)
    participant Old as Previous model, hot standby (20)
    participant A as actuator_drv (58)
    participant E as Eval thread (25)
    participant MM as model_mgr (30)
    Note over S,Old: New commands. Old stays connected but is not asked.
    alt a per-tick check fails: rule (a) V1 to V3, or rule (b) V4
        S->>New: request, through New's caller thread
        New-->>S: u_ai fails a check, or no answer within 3 ms
        S->>S: SAFE, then ROLLBACK (rule a or b) in the same tick
        S->>A: MsgSend u_safe
    else the state leaves E: rule (c)
        S->>S: SAFE, not blamed, and a rule (c) job for the eval thread
        S->>A: MsgSend u_safe
        S-)E: pulse: wake up
        E->>New: twin rollout of verdict_steps = 100 ticks, in chunks of up to 20 calls per wake-up
        E->>E: the same rollout with the LQR
        E-->>S: GUILTY: New fails and the LQR recovers
        S->>S: next tick start: ROLLBACK (rule c), if the excursion fell inside probation
    end
    Note over S: Old becomes the active model (STABLE), New's slot is marked dead
    loop every tick, while ctrl_safe commands
        S->>Old: request, through Old's own caller thread
        Old-->>S: u_ai, checked but not applied
        S->>A: MsgSend u_safe
    end
    Note over S: t_recover_ticks = 100 ticks in a row of valid outputs with V(x) below c_in
    S->>S: RECOVER: Old commands again
    S->>A: MsgSend Old's u_ai
    par cleanup, off the control path
        E->>E: closes New's connection and frees its slot
    and
        MM->>MM: New has had no role for 1 s: HAM detach, SIGTERM, SIGKILL 1 s later if needed
    end
```

1. **Before the fault.** The promoted model, New, commands on probation. The model it replaced,
   Old, keeps its connection and its own caller thread as the hot standby, but the loop does not
   ask it.
2. **Rule (a) or (b).** The check fails in the tick itself. `to_safe()` puts `ctrl_safe` in
   command and `rollback()` swaps the roles before the actuator call, so that tick's force is
   already `u_safe` (`target/supervisor/main.c`).
3. **Rule (c).** The tick in which the state leaves E is already a switch to `ctrl_safe`, but not
   a blamed one. The eval thread runs the two twin rollouts below the control path and hands a
   guilty verdict back through shared state. The loop applies it at the start of its next tick,
   in `apply_eval_decisions()`. A verdict for an excursion that began inside the probation window
   still rolls back after the window has closed (R5).
4. **The swap.** The standby becomes the active model, STABLE, with no standby behind it. With no
   standby, nothing becomes active and `ctrl_safe` keeps command.
5. **Back to the previous model.** The loop asks Old in every tick and checks its answers, while
   `ctrl_safe` still commands. After 100 valid ticks in a row with V(x) below c_in, Old commands
   again (SUP-4). The hand-back is bumpless, as described in
   [The checks, authority and blame](#the-checks-authority-and-blame).
6. **Cleanup.** The eval thread closes the rolled-back model's connection. `model_mgr` sees, in
   the roles the supervisor publishes, that the version has had no role for 1 s, detaches it from
   HAM so that it is not restarted, and terminates it (MM-3).

## Deadlines against an untrusted server

In every tick the supervisor needs an answer, within 3 ms, from a process it does not trust. QNX
makes this look easy with `MsgSend()` and `TimerTimeout()`. I found three ways in which that
alone is not enough, and each one changed the design.

### 1. Priority inheritance: the hung model must not take the supervisor's priority

By default, a QNX server thread runs at the priority of the client whose message it is serving.
That is usually right, because it prevents priority inversion, but for an untrusted server it is
a trap. If the model hangs while serving the supervisor at 55, it keeps spinning at 55. On the
same CPU, `ctrl_safe` then receives the supervisor's next request and also inherits 55, but the
model got there first and FIFO scheduling does not preempt at equal priority, so `ctrl_safe` never
runs. The supervisor stays blocked for the whole hang. I measured 3 s, about 300 ticks without a
command to the plant: the whole control loop lost, not a few missed deadlines. Its 2 ms deadline
on `ctrl_safe` did not fire either. The message had already woken `ctrl_safe`'s thread, which
then could not run, and that is the case in which a `TimerTimeout()` does not release the client
(finding 2 below).

The fix (QNX-3) is that `ctrl_ai` creates its channel with `_NTO_CHF_FIXED_PRIORITY`
(`ipc_server_attach()` in `target/lib/ipc.c`), so it always runs at its own 20. `ctrl_safe`
keeps the default inheritance, because it should serve the supervisor at 55. Evidence:
[`2026-12-02_qnx3_priority_inheritance.md`](evidence/2026-12-02_qnx3_priority_inheritance.md).

### 2. A deadline that does not hold: the loop never sends to a model

With the fixed-priority channel in place, a different failure appeared. The supervisor's message
wakes the model's thread, which was RECEIVE-blocked, and that thread becomes READY at its fixed
20. If any thread between 21 and 54 holds the model's CPU, the model never runs, and the 3 ms
`TimerTimeout` then does not release the supervisor until the model does run. In the experiment
the supervisor went 4 s without a tick, and in the real configuration with two loads it lost
2.2 s (218 ticks).

`target/tools/tmo_minimal.c` reproduces this with no Canary code and shows where the deadline
holds and where it does not. It holds while the request is still queued (SEND-blocked), and it
holds once the server thread has run with the message. It does not hold when the message itself
woke a RECEIVE-blocked server thread that cannot run; in that case the client stays blocked for
as long as the starvation lasts. Fixed priority is not the cause: it is how a load between 21 and
54 can keep the model's thread off the CPU. With an inheriting server, the same happened to
`ctrl_safe` in finding 1.

The behavior is consistent with the receive, meaning the copy of the message, being completed by
the receiving thread itself, which the timeout then has to wait for. The QNX 8.0 documentation
does not describe this case: the `TimerTimeout()` page names only servers with
`_NTO_CHF_UNBLOCK`, which neither channel has, and the `MsgSend()` page says the transfer to a
RECEIVE-blocked thread "occurs immediately". I report it as observed behavior of this QNX 8.0
build, reproducible with one command ([root cause](evidence/2026-12-02_tmo_root_cause.md)).

The design change (SUP-2), in `target/supervisor/ai_call.c`, is that the 10 ms loop never makes the
`MsgSend` to a model. Each model slot has a **caller thread** at 54, and the loop posts a request
to it with `MsgSendPulse()`, which never blocks. The loop then waits on **its own private
channel** with `TimerTimeout(_NTO_TIMEOUT_RECEIVE | TIMER_ABSTIME)`, up to the 3 ms deadline. No
untrusted thread takes part in that wait, so the deadline holds, and when it expires the tick
goes on with `u_safe`.

A caller that is still stuck on an earlier request marks its slot busy. The loop does not send
again, and it counts each tick as a V1 timeout of that model until the call returns or the hang
killer acts. Late results carry an old sequence number and are discarded. There is one caller per
slot, so a stuck model never delays another one, such as the standby after a rollback.

I considered a different design, with requests sent by pulse and replies returned through shared
memory, and rejected it. The model, running as uid 1001, would have to pulse a root-owned channel
of the supervisor. That needs `PROCMGR_AID_CONNECTION` and a connection from the untrusted side
into the trusted one, which is exactly what the isolation removes. With caller threads, `ctrl_ai`
and its protocol stay as they are.

After the fix, every cell of the priority-inheritance experiment lost 0 ticks, whether the channel
was fixed or inherited and with or without a load, and so did the real configuration with two
loads ([after the fix](evidence/2026-12-02_sup2_ai_caller.md)). The fixed-priority channel is still
necessary: without it, a hung model now spins at its caller's 54 and takes a whole CPU away from
everything below 54.

### 3. `_NTO_CHF_UNBLOCK` and the watchdog

A server that creates its channel with `_NTO_CHF_UNBLOCK` is told by a pulse when a client wants
to unblock, and the client stays blocked until the server replies. The kernel leaves that
decision to the server, `TimerTimeout` included.

Any unprivileged process may set this flag, so a hostile model can set it, ignore the unblock
pulses, and hold its client indefinitely. That client could be a caller thread, and the loop is
protected from that by the design above. It could also be the eval thread, during shadow or twin
requests, or `model_mgr`, during the warm-up. The code reviewer found this (finding R1), and `hostile_ai`
reproduced it: the eval thread was held for 60 s, and `/dev/canary/status` stopped answering.

Canary's own servers create their channels without `_NTO_CHF_UNBLOCK` (`ipc_server_attach()`),
but a model's channel is the model's choice, so the fix is a watchdog. In the supervisor, the
eval thread publishes which model it is waiting on and since when (`wd_enter()` and `wd_leave()`
in `eval.c`). Once a wait passes 1 s, the 10 ms loop posts a kill request through the hang-kill
path. In `model_mgr`, the hang killer thread also watches its own warm-up sends. The hostile model
is killed within about 1 s, and its pending requests return. Reproducers R1a and R1b in
`test_review.sh` fail without the fix and pass with it.

The lesson is that a deadline on a call to an untrusted server is only as good as what can still
run when the server misbehaves. The code that waits must never depend on that server, and
something above the server must be able to kill it.

### Reading a switch in the kernel trace

`target/scripts/trace_hang.sh` records a kernel trace (QNX-1) with `tracelogger` while the active model
hangs. In my text and PNG extraction (`host/trace/kev_switch.py`), the tick of the timeout reads
like this:

| µs from the tick pulse | Supervisor |
| --- | --- |
| 0 | the tick's timer pulse arrives |
| 24–58 | `MsgSend` to `ctrl_safe` with a 2 ms deadline; **`u_safe` is in hand** |
| 61 | `MsgSend` to `ctrl_ai` with a 3 ms deadline. The model receives it and never replies; it spins at its own priority 20 |
| 3,807 | kernel `TIMER` event: the timeout expires, and the kernel unblocks the send |
| 3,849 | `MsgSend` returns −1 with `ETIMEDOUT` |
| 3,891–3,940 | `MsgSend` to `actuator_drv` with **`u_safe`**: the plant has its command **in the same tick** |

![CPU time per process around the tick whose AI request timed out](evidence/qnx1_trace/hang_switch_kvm.png)

In the next tick the send stays SEND-blocked, because the hung thread is not even receiving, and
it times out the same way. The supervisor, `ctrl_safe`, the actuator and the plant keep their
10 ms rhythm, while the hung model (red) spins at 20 and they preempt it on its own CPU.

This trace was recorded before the caller threads existed, so the `MsgSend` to the model is made
by the main thread. Today the caller thread makes it while the main thread waits on its own
channel. The tick's sequence is the same (safe answer first, the model's deadline, then the safe
command), but this trace has not been recorded again with the current code.

The `.kev` file (decompress it with `xz -d`, then open it in the QNX Toolkit for VS Code or in
Momentics), the call-by-call text and the PNG are in `docs/evidence/qnx1_trace/`
([explanation](evidence/2026-12-02_qnx1_hang_trace.md)).

## Isolation of the model

A model is untrusted code fed by an untrusted file, so it is contained in layers. Each layer is
checked from inside the model by `ctrl_ai -T` and by `target/scripts/test_iso1.sh`.

| Layer | Mechanism | What it stops |
| --- | --- | --- |
| Process | its own address space (microkernel) | writing to the supervisor's memory |
| Priority | FIFO 20, fixed-priority channel, `procnto -P 21` | starving the control path, or raising itself above 20 |
| Deadline | the caller threads and the watchdog (above) | stalling the loop or the eval thread |
| User | spawned directly as `canary_ai` (uid and gid 1001), with no supplementary groups | root's file and device permissions |
| Abilities and limits | every ability denied and locked; 32 MB of address space, no core dumps, sealed file descriptors | regaining root, mapping physical memory, spawning, opening files |
| Message check (ISO-2) | trusted servers check the sender of every message with `ConnectClientInfo()` | commanding the actuator, the plant, `ctrl_safe` or the supervisor directly |
| Security policy (ISO-3) | type `canary_ai_t`, restricted by `image/secpol/canary.pol` | even *connecting* to any channel except the two system services a model needs, the logger and the disk driver |

### How a model process starts

`model_mgr` spawns every `ctrl_ai` with `posix_spawn()`, directly as uid and gid 1001
(`POSIX_SPAWN_SETCRED`), at its priority (`POSIX_SPAWN_SETSCHEDULER`), and in its security type
`canary_ai_t` (`secpol_posix_spawnattr_settypeid()`). Before spawning, `model_mgr` clears its own
supplementary groups, because a spawned child keeps its parent's, and I measured that the child
otherwise kept group 0.

When HAM restarts a dead instance, it runs the restart line, which goes through
`target/tools/canary_exec`. That tool drops the supplementary groups, sets the gid and then the
uid, switches to `canary_ai_t`, checks that root cannot come back, and only then executes
`ctrl_ai`. The type switch comes after the uid change because `canary_ai_t` has no `setuid`
ability.

Inside `ctrl_ai`, the startup order is:

| Step | What | Why here |
| --- | --- | --- |
| 1 | resource limits: 32 MB of address space, no core dumps, at most 4 open files | first, so that nothing that follows can exceed them |
| 2 | register its service name | allowed without privileges |
| 3 | if still root, as defense in depth, drop the groups, the gid and the uid. In every case, check the exact uid and gid, that there is no other group and that root cannot come back; then deny and lock every QNX ability | before touching any input |
| 4 | read and validate the model file | the model is the untrusted input, so it is parsed only without privileges. On failure it waits 1 s and exits, so HAM retries at most once a second |
| 5 | seal the file descriptors: all close-on-exec, and the file limit set to exactly the descriptors in use (stdin from `/dev/null`, stdout and stderr to its log) | no new file can be opened from then on |

### Message check against security policy

The question is whether the model can command the actuator itself, bypassing the supervisor. The
fault `open_actuator` tries exactly that: `name_open("canary/actuator")`, then a full-force
command.

Abilities cannot stop it. Connecting to a channel and sending a message is not guarded by any
`procmgr` ability; `PROCMGR_AID_CONNECTION` covers only pulses to another user's channel. A
server cannot refuse a `name_open()` either: the QNX 8.0 page lists no `EPERM` for it, and the
server receives nothing when it happens.

The message check (ISO-2) acts on each message. `actuator_drv`, `plant_sim`, `ctrl_safe` and the
supervisor's command channel call `ConnectClientInfo()` on every message (`ipc_client_ok()`) and
accept only an effective uid of 0. Anything else gets `MsgError(EPERM)` and a rate-limited log
line, and `model_mgr` likewise refuses non-root opens of `/dev/canary/*`. The model can open the
connection, but nothing it sends is obeyed.

The security policy (ISO-3) acts on the connection itself. With the image's policy, the kernel refuses the
`name_open()`, because `canary_ai_t` lacks `channel_connect:user_root_t`, and `secpolgenerate`
logs the refusal in `/dev/secpolgenerate/errors` and in slog2. `canary.pol` grants the type only
what a model needs: `nonroot`, attaching its own name, and connecting to the system logger and the
disk driver.

Under a policy, abilities belong to the type, not to uid 0, and my first attempt showed why that
matters. In open mode an *unrestricted* type kept `setuid` after the drop to uid 1001, so
`setuid(0)` succeeded. My own "root cannot come back" checks caught it and refused to start the
model, failing closed. That is why the type is set at spawn time, and why it is a restricted one.

Both layers stay: the message check works on any image, and the security policy closes the
connection itself.

### The cost of open mode, and the production path

The image runs secpol in **open** mode, where `secpolgenerate` watches the kernel trace and learns
the policy for every process that has no restricted type. That observation occasionally delays a
tick by up to about 11 ms, within roughly 0.5 s of a process start such as a spawn or a HAM
restart.

I confirmed the cause. With `secpolgenerate` blinded, because `tracelogger` held the trace, 16
spawn cycles produced 0 late ticks; with `secpolgenerate` watching, they produced 9. A kernel
trace cannot show the delay directly, because taking the trace blinds `secpolgenerate` and the
delay goes away ([evidence](evidence/2026-12-02_secpol_open_jitter.md)).

The supervisor counts these ticks as platform faults, so `ctrl_safe` commands them and no model is
blamed. In the demo, the kick comes more than 12 s after the last spawn, so the cost never falls
between the kick and the rollback. A production system would build the image with
`--secpol=secure`, with a complete compiled policy for every process and no `secpolgenerate`
(ISO-4, not built).

## Availability: HAM and the hang killer

Safety does not depend on any of this, because `ctrl_safe` commands from the first late tick.
What follows only brings the model back.

For a **crash**, `model_mgr` attaches every instance to HAM from outside, by pid
(`ham_ext_attach()`), with a restart action. The instance itself never holds a HAM connection.
An earlier version did, and as root, so a compromised model could have used that connection to
register actions that HAM would run as root.

For a **hang**, there is no heartbeat, because the supervisor already sees a hang as missed
deadlines. After 10 blamed timeouts in a row, which is 100 ms, it publishes a kill request;
platform-fault ticks neither count toward the run nor break it. `model_mgr`'s hang killer checks
that the pid belongs to a `ctrl_ai` and kills it, and HAM sees the death and restarts it.

To **reconnect**, HAM notifies the supervisor of the death by pulse (`ham_notify.c`), and the eval
thread reopens the connection. `model_mgr` finds the new pid behind `canary/ai/<ver>` with
`ConnectServerInfo()`, for the next fault injection or kill. Control returns to the model after
the usual 1 s of valid outputs.

Over 10 hangs of the active model on KVM:

| Event | Ticks after the fault |
| --- | --- |
| `ctrl_safe` commands | 0 (same tick) |
| kill requested | +9 (the 10th blamed timeout) |
| HAM restart | +10–11 |
| back on the model | +120 (about 1.2 s) |

A crash comes back in about 1.1 s (`test_ham1.sh`). HAM's death pulse arrives within a few
milliseconds, so no run of timeouts is needed.

### A hang, step by step

From the first missed deadline of the active model until HAM restarts it. The model is STABLE
here. A model on probation is rolled back by the first blamed timeout instead (see
[A rollback, step by step](#a-rollback-step-by-step)), and `model_mgr` then terminates it as a
model with no role, not through the hang killer.

```mermaid
sequenceDiagram
    autonumber
    participant S as Supervisor loop (55)
    participant C as AI caller thread (54)
    participant M as ctrl_ai, active model (20)
    participant A as actuator_drv (58)
    participant SH as /canary_sup (shared memory)
    participant K as model_mgr hang killer (30)
    participant H as HAM
    participant E as Eval thread (25)
    S->>C: pulse: ask the model
    C->>M: MsgSend
    Note over M: the model received the request and never replies
    Note over S: the loop's own deadline expires, 3 ms after the post
    S->>S: V1, blamed at once (rule a): SAFE, hang streak 1
    S->>A: MsgSend u_safe
    loop every following tick, ctrl_safe in command
        S->>C: pulse: ask again, unless the caller is still busy
        S->>S: V1 again, blamed: hang streak + 1
        S->>A: MsgSend u_safe
    end
    Note over S: hang_kill_v1 = 10 blamed timeouts in a row
    S->>SH: HANG: kill request, a new hang_seq with the model's pid
    loop every hang_poll_ms = 10 ms
        K->>SH: read hang_seq and hang_pid
    end
    K->>K: is the pid a ctrl_ai? (/proc/pid/exefile)
    K->>M: SIGKILL
    par HAM sees the death
        H->>H: restart action: the same command line again, through canary_exec
    and
        H-)E: death pulse: HAM event
    end
    Note over S,E: Next: the loop's next send fails (LOST), the eval thread re-opens the model's name (RECONNECT), and after 100 valid ticks in a row with V(x) below c_in the model commands again (RECOVER)
```

1. **The missed deadline.** The loop posts the request to the model's caller thread and waits on
   its own channel. When that wait expires, 3 ms after the post, the timeout is blamed on the
   model at once (V1, rule (a)), and `ctrl_safe` commands in that same tick.
2. **The run of timeouts.** In every following tick the loop asks again. If the caller thread is
   still blocked on the earlier request, the loop does not send a new one and counts the tick as a
   timeout of the same model (`ai_call.c`). A reply ends the run. A platform-fault tick neither
   counts toward it nor breaks it.
3. **The kill request.** At the 10th blamed timeout in a row, the loop publishes the kill request
   in its metrics, which go to `/canary_sup`. Safety does not wait for this:
   `ctrl_safe` has commanded since the first late tick.
4. **The kill.** `model_mgr`'s hang killer reads `/canary_sup` every 10 ms. When it sees a new
   request, it checks that the pid's executable is `ctrl_ai`, so that a wrong pid kills nothing
   else, and sends `SIGKILL`.
5. **The restart.** HAM, to which `model_mgr` attached the instance by pid, sees the death and
   runs the instance's command line again through `canary_exec`, as uid 1001. A second death
   condition, which the eval thread added to the same HAM entity, sends a pulse to the eval
   thread, which records a HAM event. That pulse
   is informational: the switch to `ctrl_safe` happened long before.
6. **Afterwards.** The loop's next send to the dead instance fails with `ESRCH` or `EBADF`, and the
   loop hands the connection to the eval thread (LOST). The eval thread re-opens the model's name
   once the restarted instance has registered it (RECONNECT). After 100 ticks in a row of valid outputs
   with V(x) below c_in, the model commands again (RECOVER). The table above gives the measured times.

## Fault injection, plant reset and switch timing

**Fault injection (AI-5)** works through real-time signals. `model_mgr` serves
`/dev/canary/fault`, finds the instance's pid with `ConnectServerInfo()`, and signals it:

| Fault | Signal | The model then | Caught by |
| --- | --- | --- | --- |
| `hang` | `SIGUSR1` | receives the next request and never replies | V1, same tick |
| `nan` | `SIGRTMIN+1` | answers NaN | V2 |
| `spike` | `SIGRTMIN+2` | adds +8 N to every answer | V3 |
| `slow <ms>` | `SIGRTMIN+3`, sent with `sigqueue()` with the delay in `si_value` | delays every answer by that much | V1, once past 3 ms |
| `open_actuator` | `SIGRTMIN` | tries to command the actuator directly | the message check and the security policy |
| `clear` | `SIGUSR2` | stops every fault | |
| `crash` | `SIGSEGV` | dies | V1, then HAM |

Signals need no connection from the trusted side into the model, and the model needs none back.
`model_mgr` runs as root, so it may signal a uid 1001 process.

**Plant reset (PLT-5).** When the plant exceeds its physical limits, `plant_sim` flags `CRASHED`
and freezes, the way a real pendulum lies on its end stop. `echo reset=1 > /dev/canary/config`
makes `model_mgr` send a `CANARY_MSG_PLANT_RESET` message to `plant_sim`, which restores its
initial state. The reset takes the same message path as every other command, with the same sender
check.

**Switch timing (SUP-7).** The supervisor measures a switch where it matters, at the actuator's
acknowledgment of `u_safe`. It reports three numbers. The time from detection to `u_safe` applied
runs from the moment the supervisor detects a failure, an expired deadline or a failed check, to
the actuator's reply for that tick's `u_safe`; it is tens to a few hundred microseconds. The time
from the tick start to `u_safe` applied runs from the tick's timer pulse to the same reply, so for
a hang it includes the 3 ms deadline and comes to about 3.9 ms. The number of ticks from detection
to `u_safe` is always 0, because the check and the actuator call happen in the same pass of the
loop, right after the deadline. The counters are in `/dev/canary/status`, in the telemetry and on the
dashboard.

## Black box

In every tick the supervisor appends a 256-byte record to a ring in shared memory. The record
holds the mode and the model versions, the state, the AI, shadow, safe and applied forces, and
which checks failed and which were blamed. Every event, whether a switch, a verdict, a promotion,
a rollback or a HAM notice, adds one more record.

Each record carries the SHA-256 of the previous one, so a changed, removed or reordered record
breaks the chain. Every second, `blackbox` publishes the latest sequence number and hash in slog2
and over UDP, and a host that keeps these anchors detects even a tail that was rewritten and
re-chained (`bbverify --anchors`).

The ring lives in shared memory, so it survives a crash of the supervisor. `blackbox` saves
windows of it to files around important events, when the supervisor stops, and every 5 s. Each
file is written under a temporary name, `fsync`ed and then renamed, on a qnx6 file system, and
`host/bbverify.py` checks a file and names the first broken record. The black box costs 12.5 µs
per tick on average, 0.13 % of the period (KVM, image with the security policy). The ring is
root-only (`/canary_bb`, mode 0600), and so are the dumps (0600, in a 0700 directory).

### What survives what

| Event | Ring in shared memory (last ~11 min) | Dumps in `/data/canary/bb` | External anchors |
| --- | --- | --- | --- |
| supervisor crash or `kill -9` | survives; HAM restarts the supervisor at once, its first record (`START`, marked as a restart) makes `blackbox` dump the last 15 s, and it continues the same chain | survive | keep flowing from `blackbox` |
| `blackbox` crash | survives; a restarted `blackbox` reads it again | survive | stop until it restarts |
| QNX reboot (QEMU restart) | lost, since it is RAM | survive: `/data` is a qnx6 partition, and `boot-kvm.sh` replaces the disk only when a new image is built | the host keeps everything already received |
| image rebuild | lost | lost: the new disk replaces the old one | the host keeps everything already received |
| power cut | lost, including everything after the last dump (at most about 5 s plus the cut) | a dump that exists is complete | the host keeps everything already received |

On real hardware, a black box that survives a power cut would also need the ring in memory that
survives a reset, or written straight to non-volatile storage; dumps on a power-safe file system,
`fsync`ed, which Canary already does; and the anchors stored on a machine the target cannot
rewrite.

## What guarantees what

**Safety is the supervisor's job, every 10 ms.** Every model request has a deadline that does not
depend on the model, and a late, missing or invalid answer hands that very tick to `ctrl_safe`.
Nothing the model does can delay this: it runs at a lower fixed priority, in its own address
space, without privileges, and it talks only through bounded message passing to a thread that is
not the loop.

**Correct blame is the job of the rules and the eval thread, within a few ticks.** A push from
outside does not make a good model guilty, and a model that could not have handled the push is
rolled back.

**Availability is the job of `model_mgr` and HAM.** A hung model is restarted 10 to 11 cycles
after it hangs, and drives again about 1.2 s after the hang. HAM also restarts the
supervisor itself if it dies, with the verified controller in command
([known limits](#known-limits)).

**Accountability is the black box's job.** Every tick and every decision is recorded, the chain
is verifiable, and it is anchored off the target.

## Known limits

**V1 under QEMU TCG.** TCG emulates x86 in software, and every now and then it pauses the virtual
CPU that runs a model for a few milliseconds while the supervisor's CPU keeps running. The
supervisor wakes on time and its deadline fires on time, so it cannot tell this pause from a model
that is too slow, and it blames V1. On TCG I measured up to 6.5 ms inside `ctrl_ai` for an
inference that takes microseconds, and 16 of 20 test runs passed. On KVM it is rare but not
zero. In the regression of 2026-12-11 it happened once in 32 runs of the lifecycle test: a new
shadow was rejected by V1 at its third check. The next batch passed 20 of 20, with no false blame
([record](evidence/2026-12-11_regression_verif2.md)). The failure is conservative, since the worst outcome is a
needless rollback or rejection and `ctrl_safe` commands that tick. To diagnose it, each `ctrl_ai`
reply carries its internal service time, and the first reply after a blamed V1 logs how long the
late request took inside the model.

**Rule (b) on a real plant.** Rule (b) uses the plant model's one-step prediction, which is exact
here because the plant and the supervisor's twin share `common/cartpole.c`. A real plant adds
model error from its parameters, friction and actuation delay, so rule (b) would need a margin
sized to the measured prediction error. A residual detector would measure that error, and it
would also see a push in its first tick (SUP-9, not built).

**A virtual machine is not hardware.** Every measurement so far comes from QEMU. On real
hardware, the `hw` platform profile (200 µs) still has to be validated with
`target/tools/timerlat`, and the black box needs the persistence described [above](#what-survives-what).

**Security policy in open mode.** The cost described in
[the cost of open mode](#the-cost-of-open-mode-and-the-production-path) remains until the image is
built in secure mode with a complete policy (ISO-4). Running one full lifecycle before
the demo (`rec_demo.sh --warmup`) was measured and does not help: 4 late ticks with it against 5
without it, over three recordings each.

**A supervisor failure.** The supervisor attaches its own pid to HAM, as entity
`canary_supervisor`, with a restart action (`ham_watch_self()` in `target/supervisor/ham_notify.c`). When it dies by a signal
(`kill -9`, a crash), HAM starts `supervisor -R`. The new supervisor trusts no model: it starts
with none active, so `ctrl_safe` commands, and a model gets control back only by being deployed
again and passing shadow and probation. It continues the black box chain, and its first record
makes `blackbox` dump the last 15 s. A clean stop (`SIGTERM`) detaches from HAM first, so it is
not taken for a death.

Measured on KVM ([`test_ham3_sup.sh`](../target/scripts/test_ham3_sup.sh),
[evidence](evidence/2026-12-11_ham3_mm4.txt)): a new supervisor was already running when the test
first looked, right after the kill; the plant counted no cycle as stale (no command for more than
30 ms), the pendulum stayed up, and a second kill was handled the same way.

What it does not cover:

- **A hung supervisor.** HAM sees a death, not a supervisor that is alive but stuck, because the
  supervisor sends no heartbeat. Then nothing commands the plant: after `stale_ns` (30 ms)
  `plant_sim` applies u = 0 and flags `STALE`, and the pendulum falls in about 3 s.
- **A long gap.** Until the new supervisor sends, the plant gets no command. Here that gap was
  shorter than `stale_ns`, but nothing bounds it on a loaded system.
- **HAM itself.** HAM starts its own Guardian, which takes over if HAM dies; if both are gone,
  nothing restarts the supervisor or a model.

On real hardware, the answer to all three is the one described under optional hardware below:
an actuator controller with its own watchdog, which goes to a safe output when the commands stop.

**Optional hardware.** The actuator is a process in loopback mode. The design keeps
`actuator_drv` as the only path to the actuator, so a microcontroller with its own watchdog can
take its place without changing the supervisor; that link is not built.

**Deferred review findings.** Seven findings of the code review are deferred and one more is
partly fixed, each with its reason and mitigation. None of them changes who commands a tick. They
are listed in [QUALITY.md](QUALITY.md#deferred-review-findings).
