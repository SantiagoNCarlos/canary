# Canary architecture

Canary lets an untrusted AI controller be replaced while the machine keeps running.
- A new model first runs **in shadow**: it computes, but its output is never applied.
- If it behaves, it is **promoted** and put **on probation**.
- If it misbehaves on probation, it is **rolled back** to the previous model within the same
  10 ms control period.
- A verified LQR controller (`ctrl_safe`) is always computed alongside, and takes over whenever
  the AI cannot be trusted.

Everything runs as separate QNX 8.0 processes. The demo plant is a simulated inverted pendulum
on a cart.

This document explains how it works and why it is built this way. The README has the results and
the build steps.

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

Canary needs five things from the operating system. QNX 8.0 gives each of them as a native
mechanism:

| Need | QNX mechanism | Where in Canary |
| --- | --- | --- |
| A model must not be able to corrupt or stall the safety path | **Microkernel**: every driver, server and model is a separate process with its own address space; a model is just one more process | one `ctrl_ai` process per model version |
| A request to a model must have a deadline, every tick | **Synchronous message passing** with a kernel timeout on the blocking call (`MsgSend` + `TimerTimeout`) | the supervisor's calls to `ctrl_safe`, the models and the actuator |
| The safety path must always run first | **Fixed-priority preemptive scheduling** (`SCHED_FIFO`), with control over priority inheritance per channel, and a priority ceiling for unprivileged processes | the priority map below |
| A crashed or hung model must come back without a human | **High Availability Manager** (HAM): death conditions, restart actions and notify pulses | `model_mgr` + `ham` |
| Operators and scripts need a simple control surface | **Resource managers**: a process serves a path, and `cat`/`echo` become the API | `/dev/canary/*` |

**Security policies** (secpol) and **abilities** add a sixth: the model may connect only to its
own channel, and it cannot regain privileges.

## Processes and priorities

```
           shared memory (state)              shared memory (metrics, events)
 plant_sim ─────────────────────► supervisor ──────────────────► telemetry ── UDP ──► dashboard
 (60, simulated world)            main 55, AI callers 54, eval 25   (10)                (host)
     ▲                              │  │  │
     │ u_applied                    │  │  └── via eval thread: u = ? (twin, live shadow) ──► ctrl_ai <shadow> (20)
 actuator_drv ◄── MsgSend: u ───────┘  ├───── via caller thread: u = ? ──────────────────► ctrl_ai <active> (20)
 (58, the only path to the actuator)   └───── MsgSend: u = ? ─────────────────────────────► ctrl_safe (50, LQR)
                                       ▲
     shell: echo ... > /dev/canary/*   │ lifecycle commands (deploy, rollback)
                  model_mgr (30) ──────┘   spawns ctrl_ai instances; serves /dev/canary
                  ham (QNX High Availability Manager): restarts a ctrl_ai that dies (watched by pid)
                  blackbox (40): saves the supervisor's hash-chained ring to /data
```

### The priority map, and why

All Canary processes use `SCHED_FIFO`, and a higher number runs first. The values live in
`common/params.json` (`prio`), and each process sets its own priority at start-up
(`rt_set_fifo()` in `target/lib/rt.c`).

| Priority | Thread | Why there |
| --- | --- | --- |
| 60 | `plant_sim` | It *is* the physical world. Physics does not wait for software, so nothing in the system may delay it. On real hardware it would not exist; the actuator and sensors would. |
| 58 | `actuator_drv` | The last step of every tick. Once the supervisor has decided, the command must reach the plant even if the supervisor's next tick is already due. |
| 55 | supervisor, main thread | The decision module. It must run every 10 ms, above every controller it judges. |
| 54 | supervisor, AI caller threads (one per model slot) | They do the `MsgSend` to the models on the loop's behalf (see [deadlines](#deadlines-against-an-untrusted-server)). Just below the loop, so the loop is never delayed by them, and above everything else, so a call goes out at once. |
| 50 | `ctrl_safe` | The verified LQR. Its answer is needed in every tick, and it must preempt anything that is not on the decision path. Its channel keeps QNX's default priority inheritance, so it serves the supervisor at 55. |
| 40 | `blackbox` | Saves windows of the ring to disk. It is above the models and `model_mgr` so that a crash-looping model cannot postpone the dump of its own crash. It is below the control path, because a file write must never delay a tick. |
| 30 | `model_mgr` and its hang killer | Lifecycle work (spawning, HAM, `/dev/canary`). It is above the models, so a busy model never delays a kill or a rollback command. It is below everything on the control path. |
| 25 | supervisor, eval thread | Slow work: shadow checks, digital-twin rollouts, the rule (c) verdicts, reconnections. It runs below the control path, so twin work can never cost a tick. It runs above the models, so a model cannot starve its own evaluation. |
| 20 | `ctrl_ai` (every model) | Untrusted. Below everything on the control path. Its channel is created with `_NTO_CHF_FIXED_PRIORITY`, so it stays at 20 even while serving a request from 54 or 55. The image's priority ceiling (`procnto -P 21`) makes 20 the highest priority any unprivileged process may take. |
| 15 | `ctrl_ai` while loading | A newly deployed model loads and warms up below the active model, then is raised to 20 when its shadow starts. |
| 10 | `telemetry` | Pure observation. It reads shared memory and sends UDP, and must never take time from anything else. |

Two things outside Canary matter too:
- QNX's own `io-sock` runs at 21, below the control path.
- `sshd` runs at 10. A test that holds every CPU with a load above 10 also locks out the shell,
  so every test load has a watchdog at 45 that kills it.

## One 10 ms tick

1. **Wake up.** A periodic timer pulse wakes the main thread. The timer is absolute and
   `TIMER_PRECISE`, so the thread can measure how late it woke against the timer's own phase
   (see V1 below).
2. **State.** The thread reads the plant state x = [cart position, cart speed, pole angle, pole
   angular speed] from shared memory, with a seqlock. A failed read keeps the previous state.
3. **`u_safe`.** It asks `ctrl_safe` with a 2 ms deadline. If that fails, it computes the same
   LQR law itself.
4. **`u_ai`.** It posts the request to the active model's caller thread by pulse, then waits on
   its own channel for the result, up to 3 ms. The caller thread does the `MsgSend` to
   `ctrl_ai`.
5. **Authority.** It checks `u_ai` (rules below) and decides who commands this tick. If the AI
   fails any check, `u_safe` is applied in this same tick.
6. **Blame.** It decides whether the failure counts against the model. On probation, a blamed
   failure rolls the model back now.
7. **Actuator.** It sends the chosen force to `actuator_drv`, with a 2 ms deadline.
8. **Records.** It appends the black box record, publishes metrics and events in shared memory,
   and wakes the eval thread by pulse.

**The worst case is bounded by design:** 2 + 3 + 2 ms of deadlines, plus bookkeeping, is less
than 10 ms. The kernel processes a timeout on the next clock interrupt, so each deadline can
stretch by up to one clock period. The kernel trace shows a 3 ms deadline expiring after
3.79 ms, which still fits.

**Platform faults.** Before blaming a model for a missed deadline, the supervisor asks whether
it was on time itself.
- It measures its wake-up lateness every tick. If that lateness, or the lateness of the
  expired deadline, exceeds the platform profile's threshold, the tick is a platform fault.
- In a platform fault, authority is decided as usual: a model that did not answer does not
  command. But nothing is blamed.
- The thresholds (`params.json`, `platform`) were measured on each platform, not chosen:

| Profile | Threshold | Where it comes from |
| --- | --- | --- |
| `kvm` | 2,699 µs | QEMU/KVM, from the measured wake-up lateness at rest |
| `qemu` | 2,000 µs | QEMU TCG on a Mac |
| `hw` | 200 µs | real hardware, still to be validated with `timerlat` |

## The checks, authority and blame

V(x) = xᵀPx measures how far the state is from upright. P comes from the LQR design. Two sets
are defined from it:

- **R, the recoverable set:** V ≤ c_roa = 351. This is the largest level from which the LQR,
  with its force limit, was shown in simulation to bring the pendulum back.
- **E, the operating envelope:** V ≤ c_max = 281 (80 % of c_roa), |angle| ≤ 0.35 rad and
  |x| ≤ 2 m.

**Authority rule.**
- Outside E, `ctrl_safe` always commands.
- Inside E, the AI commands only if its output passes all checks.
- After any failure, control returns to the AI only after 1 s of valid outputs close to upright
  (V < 20.5).

**Bumpless hand-back.**
- "Valid" includes V3 against the applied command. So in every one of those 100 ticks, the
  hand-back tick included, the AI's output is within `du_max` (4 N) of the command `ctrl_safe`
  applied in the tick before.
- When control goes back to the AI, the actuator never jumps by more than the rate limit the AI
  itself is held to.
- This is the simpler of the two options: a threshold, with no new state. A ramp would need a
  blend state and its own timing.

**Blame** decides shadow rejection and probation rollback. It counts only failures the AI caused.

**Rule (a): V1, V2 and V3.**

| Check | Fails when | Blamed | Example |
| --- | --- | --- | --- |
| V1 deadline | the AI does not answer within 3 ms, or its process is gone | at once, unless the tick is a **platform fault** | a hung model is blamed in the same tick. If the supervisor itself wakes 4 ms late, the AI's miss is not blamed |
| V2 range | the output is NaN, infinite or beyond ±10 N | always | a model outputs NaN |
| V3 rate | the output is more than 4 N away from the command applied in the previous tick (what the actuator would see) | only if the AI's jump **from its own previous output** (applied or not) exceeds the LQR's own jump in that tick by more than 4 N. Each controller is compared with itself | during a 16 N kick, the LQR moves ~3.5 N per tick: a model moving 5 N is not blamed, a model jumping 20 N is. In SAFE the AI's output is not applied, and a model that is merely different from `ctrl_safe` is not blamed for that |

**Rule (b): V4, the one-step envelope check.**
- The supervisor predicts x one tick ahead with the plant model. V4 fails when the prediction
  with the AI's force leaves E.
- It is blamed only if the state was inside E and `u_safe`'s prediction would have stayed
  inside.
- *Example:* v4, near the edge of E after a kick, pushes out where the LQR would have held: it
  is blamed. If both forces leave E, because the kick already threw the state, it is not.

**Rule (c): judgement of an excursion.**
- When x leaves E, the eval thread runs two 1 s simulations from that state: one with the AI and
  one with the LQR.
- A run fails if it hits the physical limits or ends outside R.
- The AI is guilty only if its run fails and the LQR's does not. If both fail, the state was
  unrecoverable, and it is logged as an incident.
- The verdict arrives about 4 ticks later. Meanwhile `ctrl_safe` already commands.
- *Example:* the 16 N demo kick with v4 in command. The LQR recovers in simulation and v4 does
  not, so v4 is guilty and rolled back.

**(b) or (c): both are correct, and which one fires depends on timing.** The tick is 10 ms, and
the kick can start anywhere inside it.
- **(b) catches v4 first** when a tick samples the state still inside E, but close enough to the
  edge that v4's force would push it out.
- **(c) catches it** when the state crosses the edge between two ticks: from outside E, (c)
  judges the excursion.

Both happen within a few ticks of each other, and the plant never falls. Over the latest
regression on KVM, (c) caught v4 in 28 runs and (b) in 4.

## Model states

```
 deploy ──► SHADOW ──(10 s window passed)──► PROBATION ──(20 s, nothing blamed)──► STABLE
              │                                  │                                   │
        (blamed failure, or                (blamed failure)                  (a newer model is
         twin rollouts < 95 %)                   ▼                            promoted: it becomes
              ▼                          ROLLBACK: the previous               the hot standby)
          REJECTED                       model is active again
                                         (or ctrl_safe if there is none)
```

- **Deploy** (`echo .../v4.cnry > /dev/canary/deploy`).
  - `model_mgr` checks the file: its format, sizes and CRC. It must sit directly in the models
    directory, be owned by root and not be writable by group or others, so nobody can swap
    it after validation.
  - It spawns a `ctrl_ai` process at priority 15 and warms it up (5 replies in a row within the
    deadline).
  - It raises the process to 20 and asks the supervisor to shadow it.
- **Shadow.**
  - Every tick, the shadow's output for the real state goes through the same checks, without
    being applied.
  - Every 0.5 s, a 2 s twin rollout from a slightly perturbed state must stay in E.
  - The model passes after 10 s with at least 10 rollouts, at least 95 % of them good, and no
    blamed failure. Any blamed failure rejects it at once.
- **Promotion** swaps the active model between two ticks. The old model stays connected as a
  hot standby. A shadow is not promoted while:
  - the active model is still on probation, so the standby is always a proven model;
  - its own rule (c) verdict is pending;
  - the state is outside E.
- **Probation** lasts 20 s. A blamed failure rolls back to the standby.
  - For (a) and (b), the rollback happens in the same tick.
  - For (c), it happens in the tick the verdict arrives, even if probation ended meanwhile.
  - An unblamed excursion, such as a kick a good model handles, does not roll back.
- **Manual rollback:** `echo 1 > /dev/canary/rollback`. Status at any time:
  `cat /dev/canary/status`.

## Deadlines against an untrusted server

Each tick, the supervisor needs an answer from a process it does not trust, within 3 ms. QNX
makes this look easy: `MsgSend()` with `TimerTimeout()`. We found three ways in which that alone
is not enough. Each one changed the design.

### 1. Priority inheritance: the hung model must not take the supervisor's priority (QNX-3)

**The trap.**
- By default, a QNX server thread runs at the priority of the client whose message it is serving.
  This is usually right: it prevents priority inversion.
- For an untrusted server it is a trap. If the model hangs while serving the supervisor (55), it
  keeps spinning at 55.
- On its CPU, `ctrl_safe` then gets the supervisor's next request and also inherits 55. The model
  got there first, and FIFO does not preempt at equal priority, so `ctrl_safe` never runs.
- The supervisor stays blocked for the whole hang. Measured: 3 s, about 300 ticks without a
  command to the plant. That is the whole control loop lost, not a few missed deadlines.

**The fix.**
- `ctrl_ai` creates its channel with `_NTO_CHF_FIXED_PRIORITY` (`ipc_server_attach()` in
  `target/lib/ipc.c`), so it always runs at its own 20.
- `ctrl_safe` keeps the default inheritance: it should serve the supervisor at 55.

Evidence: [`2026-12-02_qnx3_priority_inheritance.md`](evidence/2026-12-02_qnx3_priority_inheritance.md).

### 2. A deadline that does not hold: the loop never sends to a model (SUP-2)

**What we found.** With the fixed-priority channel, a different failure appeared.
- The supervisor's message wakes the model's thread, which was RECEIVE-blocked. That thread
  becomes READY at its fixed 20.
- If any thread between 21 and 54 holds the model's CPU, the model never runs.
- **The 3 ms `TimerTimeout` then does not release the supervisor until the model runs.**
  Measured: 4 s without a tick in the experiment, and 2.2 s (218 ticks lost) in the real
  configuration with two loads.

**Isolating it.** `target/tools/tmo_minimal.c` reproduces this with no Canary code. It shows
where the deadline holds and where it does not:
- the request is still queued (SEND-blocked): it holds;
- the server thread has already run with the message: it holds;
- the message itself woke a RECEIVE-blocked, fixed-priority server thread that cannot run: it
  **does not hold**, for as long as the starvation lasts.

The behaviour is consistent with the receive (the message copy) being completed by the receiving
thread itself, which the timeout then has to wait for. The 8.0 documentation does not describe
this case:
- the `TimerTimeout()` page names only servers with `_NTO_CHF_UNBLOCK`, and neither channel has
  it;
- the `MsgSend()` page says the transfer to a RECEIVE-blocked thread "occurs immediately".

We report it as observed behaviour of this QNX 8.0 build, reproducible with one command
([root cause](evidence/2026-12-02_tmo_root_cause.md)).

**The design change** (`target/supervisor/ai_call.c`): the 10 ms loop never does the `MsgSend`
to a model.
- Each model slot has a **caller thread** at 54. The loop posts a request to it with
  `MsgSendPulse()`, which never blocks.
- The loop then waits on **its own private channel**, with
  `TimerTimeout(_NTO_TIMEOUT_RECEIVE | TIMER_ABSTIME)` up to the 3 ms deadline. No untrusted
  thread takes part in that wait, so the deadline holds. When it expires, the tick goes on with
  `u_safe`.
- **A caller still stuck on an earlier request marks its slot busy.** The loop does not send
  again, and it counts each tick as a V1 timeout of that model, until the call returns or the
  hang killer acts.
- Late results carry an old sequence number and are discarded.
- There is one caller per slot, so a stuck model never delays another one, such as the standby
  after a rollback.

**Why not "request by pulse, reply through shared memory".** The model (uid 1001) would have to
pulse a root-owned channel of the supervisor. That needs `PROCMGR_AID_CONNECTION`, and a
connection from the untrusted side into the trusted one: exactly what the isolation removes. With
caller threads, `ctrl_ai` and its protocol stay as they are.

**Result.** Measured ([after the fix](evidence/2026-12-02_sup2_ai_caller.md)):
- 0 ticks lost in every cell of the QNX-3 matrix (fixed or inherited channel, with or without a
  load);
- 0 ticks lost in the real configuration with two loads.

The fixed-priority channel stays necessary. Without it, a hung model now spins at its caller's
54, and takes a whole CPU from everything below 54.

### 3. `_NTO_CHF_UNBLOCK` and the watchdog (code review R1)

**What `_NTO_CHF_UNBLOCK` does.** A server that creates its channel with this flag is told, by a
pulse, when a client wants to unblock. Until the server replies, the client stays blocked: the
kernel leaves that decision to the server, and `TimerTimeout` included.

**The attack.** Any unprivileged process may set the flag. A hostile model with it, which ignores
the unblock pulses, holds its client for ever. The client could be:
- a caller thread: the loop is protected by the design above;
- the eval thread, during shadow or twin requests;
- `model_mgr`, during the warm-up.

The reviewer found this, and `hostile_ai` reproduced it: the eval thread was held for 60 s, and
`/dev/canary/status` stopped answering.

**The fix.** Canary's own servers create their channels without `_NTO_CHF_UNBLOCK`
(`ipc_server_attach()`), but a model's channel is the model's choice. So:
- **in the supervisor,** the eval thread publishes which model it is waiting on and since when
  (`wd_enter()`/`wd_leave()` in `eval.c`). Once a wait passes 1 s, the 10 ms loop posts a kill
  request through the hang-kill path;
- **in `model_mgr`,** the hang killer thread also watches its own warm-up sends.

The hostile model is killed within about 1 s, and its pending requests return. Reproducers R1a
and R1b in `test_review.sh` fail without the fix and pass with it.

**The lesson, in one line:** a deadline on a call to an untrusted server is only as good as what
can still run when the server misbehaves. So the code that waits must never depend on that
server, and something above it must be able to kill it.

### Reading a switch in the kernel trace (QNX-1)

`target/scripts/trace_hang.sh` records a kernel trace (`tracelogger`) while the active model
hangs. In the System Profiler, or in our text and PNG extraction (`host/trace/kev_switch.py`),
the tick of the timeout reads like this:

| µs from the tick pulse | Supervisor |
| --- | --- |
| 0 | the tick's timer pulse arrives |
| 24–58 | `MsgSend` to `ctrl_safe` with a 2 ms deadline; **`u_safe` is in hand** |
| 61 | `MsgSend` to `ctrl_ai` with a 3 ms deadline. The model receives it and never replies; it spins at its own priority 20 |
| 3,807 | kernel `TIMER` event: the timeout expires, and the kernel unblocks the send |
| 3,849 | `MsgSend` returns −1, `ETIMEDOUT` |
| 3,891–3,940 | `MsgSend` to `actuator_drv` with **`u_safe`**: the plant has its command **in the same tick** |

![CPU time per process around the tick whose AI request timed out](evidence/qnx1_trace/hang_switch_kvm.png)

- In the next tick, the send stays SEND-blocked, because the hung thread is not even receiving.
  It times out the same way.
- The supervisor, `ctrl_safe`, the actuator and the plant keep their 10 ms rhythm. The hung model
  (red) spins at 20, and they preempt it on its own CPU.

This trace was recorded before the caller threads existed, so the `MsgSend` to the model is made
by the main thread. Today the caller thread makes it, and the main thread waits on its own
channel. The timeline of the tick is the same.

Files: the `.kev` (`xz -d`, then open it in the QNX Toolkit for VS Code or Momentics), the
call-by-call text and the PNG are in `docs/evidence/qnx1_trace/`
([explanation](evidence/2026-12-02_qnx1_hang_trace.md)).

## Isolation of the model

A model is untrusted code fed by an untrusted file. It is contained in layers. Each layer is
checked from inside the model by `ctrl_ai -T` and `target/scripts/test_iso1.sh`.

| Layer | Mechanism | What it stops |
| --- | --- | --- |
| Process | its own address space (microkernel) | writing to the supervisor's memory |
| Priority | FIFO 20, fixed-priority channel, `procnto -P 21` | starving the control path; raising itself above 20 |
| Deadline | the caller threads and the watchdog (above) | stalling the loop or the eval thread |
| User | spawned directly as `canary_ai` (uid/gid 1001), no supplementary groups | root's file and device permissions |
| Abilities and limits | every ability denied and locked; 32 MB of address space, no core, fds sealed | regaining root, mapping physical memory, spawning, opening files |
| Message check (ISO-2) | trusted servers check every message's sender with `ConnectClientInfo()` | commanding the actuator, the plant, `ctrl_safe` or the supervisor directly |
| Security policy (ISO-3) | type `canary_ai_t`, restricted to `image/secpol/canary.pol` | even *connecting* to any channel except the two system services a model needs (the logger and the disk driver) |

### How a model process starts

`model_mgr` spawns every `ctrl_ai` with `posix_spawn()`:
- **directly as uid/gid 1001**, with `POSIX_SPAWN_SETCRED`;
- **at its priority**, with `POSIX_SPAWN_SETSCHEDULER`;
- **in its security type `canary_ai_t`**, with `secpol_posix_spawnattr_settypeid()`.

`model_mgr` clears its own supplementary groups first, because a spawned child keeps its
parent's (measured: group 0).

When HAM restarts a dead instance, it runs the restart line, which goes through
`target/tools/canary_exec`. That tool:
1. drops the groups;
2. sets the gid, then the uid;
3. switches to `canary_ai_t`;
4. checks that root cannot come back, and only then executes `ctrl_ai`.

The type switch comes after the uid change, because `canary_ai_t` has no `setuid` ability.

Inside `ctrl_ai`, the start-up order is:

| Step | What | Why here |
| --- | --- | --- |
| 1 | resource limits: address space 32 MB, no core dumps, at most 4 open files | first, so nothing that follows can exceed them |
| 2 | register its service name | allowed without privileges |
| 3 | if still root (defence in depth): drop groups, gid, uid. In every case, check the exact uid and gid, that there is no other group and that root cannot come back; then deny and lock every QNX ability | before touching any input |
| 4 | read and validate the model file | the model is the untrusted input, so it is parsed only without privileges. On failure it waits 1 s and exits, so HAM retries at most once a second |
| 5 | seal the file descriptors: all close-on-exec, the file limit set to exactly the fds in use (stdin `/dev/null`, stdout and stderr to its log) | no new file can be opened from now on |

### Message check (ISO-2) against security policy (ISO-3)

**The question.** Can the model command the actuator itself, bypassing the supervisor? The fault
`open_actuator` tries exactly that: `name_open("canary/actuator")`, then a full-force command.

**Abilities cannot stop it.**
- Connecting to a channel and sending a message is not guarded by any `procmgr` ability.
- `PROCMGR_AID_CONNECTION` covers only pulses to another user's channel.
- And a server cannot refuse a `name_open()` either. The 8.0 page lists no `EPERM`, and the
  server receives nothing for it.

**ISO-2 acts on the message.**
- `actuator_drv`, `plant_sim`, `ctrl_safe` and the supervisor's command channel call
  `ConnectClientInfo()` on **every message** (`ipc_client_ok()`), and accept only euid 0.
  Anything else gets `MsgError(EPERM)` and a rate-limited log line.
- `model_mgr` refuses non-root opens of `/dev/canary/*`.
- The model can open the connection, but nothing it sends is obeyed.

**ISO-3 acts on the connection.**
- With the image's security policy, the kernel refuses the `name_open()` itself:
  `canary_ai_t` lacks `channel_connect:user_root_t`.
- secpolgenerate logs the refusal in `/dev/secpolgenerate/errors` and slog2.
- `canary.pol` grants the type only what a model needs: `nonroot`, attaching its own name, and
  connecting to the system logger and the disk driver.

**Under a policy, abilities belong to the type, not to uid 0.** Our first attempt showed it:
- in open mode, an *unrestricted* type kept `setuid` after the drop to 1001, so `setuid(0)`
  succeeded;
- our own "root cannot come back" checks caught it and refused to start the model (fail
  closed);
- that is why the type is set at spawn, and why it is restricted.

Both layers stay. ISO-2 works on any image, and ISO-3 closes the connection itself.

### The cost of open mode, and the production path

The image runs secpol in **open** mode: `secpolgenerate` watches the kernel trace and learns the
policy for every process that has no restricted type.
- **The cost.** That observation delays an occasional tick by up to ~11 ms, within about 0.5 s
  of a process start (a spawn or a HAM restart).
- **The cause, confirmed.**
  - With `secpolgenerate` blind, because `tracelogger` holds the trace: 0 late ticks in 16
    spawn cycles.
  - With `secpolgenerate` watching: 9.
  - A kernel trace cannot show the delay directly: taking the trace blinds `secpolgenerate`,
    and the delay goes away.
  - Evidence: [`2026-12-02_secpol_open_jitter.md`](evidence/2026-12-02_secpol_open_jitter.md).
- **How the system handles it.** The supervisor counts these ticks as platform faults:
  `ctrl_safe` commands, and no model is blamed.
- **The demo.** The kick comes more than 12 s after the last spawn, so the cost never falls in
  the kick-to-rollback window.
- **Production** would build the image with `--secpol=secure`, with a complete compiled policy
  for every process and no `secpolgenerate` (ISO-4, not built).

## Availability: HAM and the hang killer

**Safety does not need any of this.** `ctrl_safe` commands from the first late tick. What follows
only brings the model back.

- **Crash.**
  - `model_mgr` attaches every instance to HAM from outside, by pid (`ham_ext_attach()`), with a
    restart action.
  - The instance itself never holds a HAM connection. Until 25/11 it did, and as root, and a
    compromised model could have used it to register actions that HAM runs as root.
- **Hang.**
  - There is no heartbeat: the supervisor already sees a hang as missed deadlines.
  - After 10 blamed timeouts in a row, it publishes a kill request. That is 100 ms; platform-fault
    ticks neither count nor break the run.
  - `model_mgr`'s hang killer checks that the pid is a `ctrl_ai` and kills it. HAM sees the
    death and restarts it.
- **Reconnect.**
  - HAM notifies the supervisor of the death by pulse (`ham_notify.c`), and the eval thread
    re-opens the connection.
  - `model_mgr` finds the new pid behind `canary/ai/<ver>` with `ConnectServerInfo()`, for the
    next fault injection or kill.
  - Control returns to the model after the usual 1 s of valid outputs.

Measured on KVM, 10 hangs of the active model:

| Event | Ticks after the fault |
| --- | --- |
| `ctrl_safe` commands | 0 (same tick) |
| kill requested | +9 (the 10th blamed timeout) |
| HAM restart | +10–11 |
| back on the model | +120 (≈ 1.2 s) |

A crash comes back in about 1.1 s (`test_ham1.sh`). HAM's death pulse arrives within a few
milliseconds, so no timeout run is needed.

## Fault injection, plant reset and switch timing

**Fault injection (AI-5)** runs through real-time signals. `model_mgr` serves
`/dev/canary/fault`, finds the instance's pid with `ConnectServerInfo()`, and signals it:

| Fault | Signal | The model then | Caught by |
| --- | --- | --- | --- |
| `hang` | `SIGUSR1` | receives the next request and never replies | V1, same tick |
| `nan` | `SIGRTMIN+1` | answers NaN | V2 |
| `spike` | `SIGRTMIN+2` | adds +8 N to every answer | V3 |
| `slow <ms>` | `SIGRTMIN+3`, sent with `sigqueue()`, the delay in `si_value` | delays every answer by that much | V1 once past 3 ms |
| `open_actuator` | `SIGRTMIN` | tries to command the actuator directly | ISO-2 / ISO-3 |
| `clear` | `SIGUSR2` | stops every fault | |
| `crash` | `SIGSEGV` | dies | V1, then HAM |

Signals need no connection from the trusted side into the model, and the model needs none back.
`model_mgr` runs as root, so it may signal a uid 1001 process.

**Plant reset (PLT-5).**
- When the plant exceeds its physical limits, `plant_sim` flags `CRASHED` and freezes, as a real
  pendulum lies on its stop.
- `echo reset=1 > /dev/canary/config` makes `model_mgr` send a `CANARY_MSG_PLANT_RESET` message
  to `plant_sim`, which restores its initial state. The reset takes the same message path as
  every other command, with the same sender check.

**Switch timing (SUP-7).** The supervisor measures a switch at the point where it matters: when
the actuator acknowledges `u_safe`.
- *Detection → `u_safe` applied:* from the moment the supervisor detects a failure (the
  deadline expired, or a check failed) to the actuator's reply for that tick's `u_safe`. It is
  tens to a few hundred µs.
- *Tick start → `u_safe` applied:* from the tick's timer pulse to the same reply. For a hang it
  includes the 3 ms deadline, about 3.9 ms.
- *Ticks from detection to `u_safe`:* always **0**. The detection and the switch happen in the
  same tick, because the deadline, the checks and the actuator call are all inside the tick's
  budget.

The counters are in `/dev/canary/status`, in the telemetry and on the dashboard.

## Black box

- **What is recorded.** Every tick, the supervisor appends a 256-byte record to a ring in shared
  memory. It holds:
  - the mode and the model versions;
  - the state;
  - the AI, shadow, safe and applied forces;
  - which checks failed, and which were blamed.

  Every event adds one more record: a switch, a verdict, a promotion, a rollback, a HAM notice.
- **Chain.** Each record carries the SHA-256 of the previous one, so a changed, removed or
  reordered record breaks the chain.
- **Anchors.** Every second, `blackbox` publishes the latest sequence number and hash in slog2
  and over UDP. A host that keeps them detects even a re-chained tail (`bbverify --anchors`).
- **Persistence.**
  - The ring is in shared memory, so it survives a crash of the supervisor.
  - `blackbox` saves windows of it to files: around important events, when the supervisor stops,
    and every 5 s. Each file is written to a temporary name, `fsync`ed, then renamed, on qnx6.
  - `host/bbverify.py` checks a file and names the first broken record.
- **Cost.** 12.5 µs per tick on average, 0.13 % of the period (KVM, secpol image).
- **Access.** The ring is root-only (`/canary_bb` 0600), and so are the dumps (0600, in a 0700
  directory).

### What survives what

| Event | Ring in shared memory (last ~11 min) | Dumps in `/data/canary/bb` | External anchors |
| --- | --- | --- | --- |
| supervisor crash or `kill -9` | survives; `blackbox` dumps the last 15 s at once, and a restarted supervisor continues the same chain | survive | keep flowing from `blackbox` |
| `blackbox` crash | survives; a restarted `blackbox` reads it again | survive | stop until it restarts |
| QNX reboot (QEMU restart) | lost: it is RAM | survive: `/data` is a qnx6 partition, and `boot-kvm.sh` replaces the disk only when a new image is built | the host keeps everything already received |
| image rebuild | lost | lost: the new disk replaces the old one | the host keeps everything already received |
| power cut | lost, including everything after the last dump (at most about 5 s plus the cut) | a dump that exists is complete | the host keeps everything already received |

**On real hardware,** a black box that survives a power cut would also need:
- the ring in memory that survives a reset, or written straight to non-volatile storage;
- dumps on a power-safe file system, `fsync`ed (done);
- the anchors stored on a machine the target cannot rewrite.

## What guarantees what

- **Safety is the supervisor's job, every 10 ms.**
  - Every model request has a deadline that does not depend on the model.
  - A late, missing or invalid answer hands that very tick to `ctrl_safe`.
  - Nothing the model does can delay this. It runs at a lower fixed priority, in its own address
    space, without privileges, and talks only through bounded message passing to a thread that
    is not the loop.
- **Correct blame is the job of the rules and the eval thread, within a few ticks.**
  - A push from outside does not make a good model guilty.
  - A model that could not have handled it is rolled back.
- **Availability is the job of `model_mgr` + HAM, in about a second.**
- **Accountability is the black box's job.** Every tick and decision is recorded, the chain is
  verifiable, and it is anchored off the target.

## Known limits

**V1 under QEMU TCG.**
- TCG emulates x86 in software. Now and then it pauses the virtual CPU that runs a model for a
  few milliseconds, while the supervisor's CPU keeps running.
- The supervisor wakes on time, and its deadline fires on time. It cannot tell this pause from a
  model that is too slow, so it blames V1.
- Measured on TCG: up to 6.5 ms inside `ctrl_ai` for a microsecond inference, and 16 of 20 test
  runs passing. On KVM it has not happened: 20 of 20, with 0 false blames.
- The failure is conservative: the worst outcome is a false rollback or rejection. That tick is
  commanded by `ctrl_safe`.
- Diagnostics: each `ctrl_ai` reply carries its internal service time, and the first reply after
  a blamed V1 logs how long the late request took inside the model.

**Rule (b) on a real plant.**
- (b) uses the plant model's one-step prediction. Here that prediction is exact, because the
  plant and the supervisor's twin share `common/cartpole.c`.
- A real plant adds model error: parameters, friction, actuation delay. (b) would then need a
  margin sized to the measured prediction error.
- A residual detector would measure that error, and would also see a push in its first tick
  (SUP-9, not built).

**Deferred review findings.** Seven findings of the code review are deferred, each with its
reason and mitigation, and one more is partly fixed. None of them changes who commands a tick.
They are listed in the README, under "Limitations and future work".
