# Canary architecture

Canary lets an untrusted AI controller be replaced while the machine keeps running. A new model first runs **in shadow**: it computes, but its output is never applied. If it behaves, it is **promoted** and put **on probation**. If it misbehaves on probation, it is **rolled back** to the previous model within the same 10 ms control period. A verified LQR controller (`ctrl_safe`) is always computed alongside and takes over whenever the AI cannot be trusted. Everything runs as separate QNX 8.0 processes. The demo plant is a simulated inverted pendulum on a cart.

## Processes and who talks to whom

All processes use `SCHED_FIFO`; a higher number means higher priority.

```
           shared memory (state)              shared memory (metrics, events)
 plant_sim ─────────────────────► supervisor ──────────────────► telemetry ── UDP ──► dashboard
 (60, simulated world)            main 55 / eval 25                 (10)                (Mac)
     ▲                              │  │  │
     │ u_applied                    │  │  └── MsgSend: u = ? (twin + live checks) ──► ctrl_ai <shadow> (20)
 actuator_drv ◄── MsgSend: u ───────┘  ├───── MsgSend: u = ? ────────────────────► ctrl_ai <active> (20)
 (58, the only path to the actuator)   └───── MsgSend: u = ? ────────────────────► ctrl_safe (50, LQR)
                                       ▲
     shell: echo ... > /dev/canary/*   │ lifecycle commands (deploy, rollback)
                  model_mgr (30) ──────┘   spawns ctrl_ai instances; serves /dev/canary
                  ham (QNX High Availability Manager): restarts a ctrl_ai that dies (watched by pid)
```

- **One process per model version**, e.g. `ctrl_ai v2` and `ctrl_ai v4`. Each instance runs at priority 20, below everything on the control path. Its channel uses fixed priority, so a hung model keeps spinning at 20 and never at the supervisor's 55.
- **Every request has a deadline.** It is a QNX `MsgSend` with `TimerTimeout`: 2 ms for `ctrl_safe`, 3 ms for the AI, 2 ms for the actuator. When the deadline expires, the call returns and the supervisor carries on in the same tick.
- **The supervisor has two threads.**
  - The **main thread** (55) runs the 10 ms loop and makes every decision about who commands.
  - The **eval thread** (25) does slow work: judging the shadow, digital-twin simulations ("rollouts"), and re-opening connections to restarted instances.
  - They share no lock. The main thread passes snapshots and wakes the eval thread with a pulse; the eval thread posts results as single atomic words.

## One 10 ms tick

1. A periodic timer pulse wakes the main thread. It measures how late it woke up (see V1 below).
2. It reads the plant state x = [cart position, cart speed, pole angle, pole angular speed] from shared memory.
3. It asks `ctrl_safe` for `u_safe` (deadline 2 ms; if that fails, it uses its own copy of the LQR law).
4. It asks the active AI for `u_ai` (deadline 3 ms).
5. It checks `u_ai` (rules below) and decides **authority**: who commands this tick. If the AI fails any check, `u_safe` is applied in this same tick.
6. It decides **blame**: whether the failure counts against the model. On probation, a blamed failure rolls the model back now.
7. It sends the chosen force to `actuator_drv` (deadline 2 ms).
8. It publishes metrics and events in shared memory and wakes the eval thread.

The worst case is bounded by design: 2 + 3 + 2 ms of deadlines, plus bookkeeping, is less than 10 ms.

## The checks, authority and blame

V(x) = xᵀPx measures how far the state is from upright (P comes from the LQR design). Two sets are defined from it:

- **R**, the recoverable set: V ≤ c_roa = 351. This is the largest level from which the LQR was shown in simulation to bring the pendulum back.
- **E**, the operating envelope: V ≤ c_max = 281 (80 % of c_roa), |angle| ≤ 0.35 rad and |x| ≤ 2 m.

**Authority rule.** Outside E, `ctrl_safe` always commands. Inside E, the AI commands only if its output passes all checks. After any failure, control returns to the AI only after 1 s of valid outputs close to upright (V < 20.5).

**Bumpless hand-back.** "Valid" includes V3 against the applied command, so in every one of those 100 ticks, the hand-back tick included, the AI's output is within `du_max` (4 N) of the command `ctrl_safe` applied in the tick before. When control goes back to the AI, the actuator never jumps by more than the rate limit the AI itself is held to. This is the simplest of the two options: a threshold, with no new state. A ramp would need a blend state and its own timing.

**Blame** decides shadow rejection and probation rollback. It counts only failures the AI caused.

**Rule (a): V1, V2 and V3.**

| Check | Fails when | Blamed | Example |
| --- | --- | --- | --- |
| V1 deadline | the AI does not answer within 3 ms, or its process is gone | at once, unless the tick is a **platform fault**: the supervisor itself woke > 2 ms late (`qemu` profile; `hw` profile 200 µs), or the 3 ms deadline fired that late | a hung model: blamed in the same tick. QEMU stalls the virtual CPU and the supervisor wakes 4 ms late: the AI's miss is not blamed |
| V2 range | the output is NaN, infinite or beyond ±10 N | always | a model outputs NaN |
| V3 rate | the output is more than 4 N away from the command applied in the previous tick (what the actuator would see) | only if the AI's jump **from its own previous output** (applied or not) exceeds the LQR's own jump in that tick by more than 4 N: each controller is compared with itself | during a 16 N kick the LQR moves ~3.5 N per tick: a model moving 5 N is not blamed, a model jumping 20 N is. In SAFE the AI's output is not applied; a model that is merely different from `ctrl_safe` is not blamed for it |

**Rule (b): V4, the one-step envelope check.** The supervisor predicts x one tick ahead with the plant model. V4 fails when the AI's prediction leaves E. It is blamed only if the state was inside E and `u_safe`'s prediction would have stayed inside. *Example:* v4 near the edge of E after a kick pushes out while the LQR would have held: blamed. Both actions leave E because the kick already threw the state: not blamed.

**Rule (c): judgement of an excursion.** When x leaves E, the eval thread runs two 1 s simulations from that state: one with the AI and one with the LQR. A run fails if it hits the physical limits or ends outside R. The AI is guilty only if its run fails and the LQR's does not. If both fail, the state was unrecoverable and it is logged as an incident. The verdict arrives 4–5 ticks later; meanwhile `ctrl_safe` already commands. *Example:* the 16 N demo kick with v4 in command: the LQR recovers in simulation and v4 does not, so v4 is guilty and rolled back.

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

- **Deploy** (`echo .../v4.cnry > /dev/canary/deploy`). `model_mgr` checks the file (format, sizes, CRC) and starts a `ctrl_ai` process at priority 15, below the active model. It warms the instance up (5 replies in a row within the deadline), raises it to 20, and asks the supervisor to shadow it.
- **Shadow.** Every tick the shadow's output for the real state goes through the same checks, without being applied. Every 0.5 s a 2 s twin rollout from a slightly perturbed state must stay in E. The model passes after 10 s with at least 10 rollouts, at least 95 % of them good, and no blamed failure. Any blamed failure rejects it at once.
- **Promotion** swaps the active model between two ticks. The old model stays connected as a hot standby.
- **Probation** lasts 20 s. A blamed failure rolls back to the standby: in the same tick for (a) and (b), in the tick the verdict arrives for (c). An unblamed excursion, such as a kick a good model handles, does not roll back.
- **Manual rollback:** `echo 1 > /dev/canary/rollback`. Status at any time: `cat /dev/canary/status`.

## How a model process starts (isolation)

`model_mgr` spawns every `ctrl_ai` **directly as uid/gid 1001**, with SCHED_FIFO priority set in the spawn. It also clears its own supplementary groups first, because a spawned child keeps the parent's (measured: group 0). The instance never talks to HAM: `model_mgr` attaches it to HAM from outside, by pid. When HAM restarts a dead instance, it runs the same command line, sometimes as root; in that case the instance drops to 1001 itself, as its first step after registering its name.

| Step | Runs as | What | Why here |
| --- | --- | --- | --- |
| 1 | 1001 (root after a HAM restart) | resource limits: address space 32 MB, no core dumps, at most 4 open files | first, so nothing that follows can exceed them |
| 2 | same | register its service name | allowed without privileges |
| 3 | → 1001 | if it is root: clear supplementary groups, then set the group id, then the user id. In every case it then checks the exact uid/gid, that there is no other group, and that it cannot become root again, and denies and locks every QNX ability | right after the last setup step, before touching any input |
| 4 | 1001 | read and validate the model file | the model is the untrusted input, so it is parsed only without privileges. If anything fails, it waits 1 s and exits, so HAM retries at most once a second |
| 5 | 1001 | seal file descriptors: every open fd is closed-on-exec, no free slot is left, and the file limit is set to exactly the fds in use (3: stdin `/dev/null`, stdout and stderr to its log) | no new file can be opened from now on |

`ctrl_ai -T` runs this sequence and then probes it from inside (`target/scripts/test_iso1.sh`). The process cannot:

- become root again;
- map physical memory;
- start processes;
- write to `/dev/canary`;
- raise its limits or open files.

**Known gap:**

- **Priority.** An unprivileged QNX thread may set any priority from 1 to 63, and abilities only control what is above 63. A compromised `ctrl_ai` could therefore raise itself above the supervisor (55) and the plant (60). The fix is either a system-wide unprivileged ceiling of 20 (`procnto -P 20`, an image change) or moving the safety path above 63.
- **No longer a gap: the HAM connection.** Until 25/11 the instance attached itself to HAM as root and kept that connection open for its heartbeats. A compromised process could have used it to register actions that HAM runs as root. The instance now holds no HAM connection at all.

## Black box

- **What is recorded.** Every tick, the supervisor appends a 256-byte record to a ring in shared memory: mode, model versions, state, the AI, shadow, safe and applied forces, which checks failed and which were blamed. Every event gets one more record: switch, verdict, promotion, rollback, HAM notice.
- **Chain.** Each record carries the SHA-256 hash of the previous one, so a changed, removed or reordered record breaks the chain.
- **Persistence.** The ring is in shared memory, so it survives a crash of the supervisor. The `blackbox` process saves windows of it to files: around important events, when the supervisor stops, and every 5 s. `host/bbverify.py` checks a file and names the first broken record.
- **Cost.** About 50 µs per tick, 0.5 % of the period.

### What survives what

| Event | Ring in shared memory (last ~11 min) | Dumps in `/data/canary/bb` | External anchors (UDP, every 1 s) |
| --- | --- | --- | --- |
| supervisor crash or `kill -9` | survives; the `blackbox` process dumps the last 15 s at once, and a restarted supervisor continues the same chain (measured) | survive | keep flowing from `blackbox` |
| `blackbox` crash | survives; a restarted `blackbox` reads it again | survive | stop until it restarts |
| QNX reboot (QEMU restart) | lost: it is RAM | **survive** (since 25/11): `/data` is a qnx6 partition on disk, and the start script no longer overwrites it (see below) | the host keeps everything already received |
| image rebuild (`mkqnximage`) | lost | **lost**: the rebuilt disk replaces the old one | the host keeps everything already received |
| power cut | lost, including everything after the last dump. The periodic `latest.bin` bounds the loss to about 5 s plus the time of the cut | a dump that exists is complete: written to a temporary file, `fsync`, then `rename`, on qnx6 (power-safe) | the host keeps everything already received |

**`/data` on QEMU.** `/data` is the qnx6 partition `hd0t179` of the QEMU disk file `disk-qemu`; it is not RAM.

- **Until 25/11** the Mac's start script ran `rsync -a --delete` from the image build folder on every boot. That folder holds the pristine disk just as `mkqnximage` produced it, and the Mac's copy, changed while QEMU ran, was always overwritten.
- **Now** it runs `rsync -a -u`, which never replaces a file that is newer on the Mac. `/data` survives restarts; only a rebuilt image, which is newer, replaces it.
- **Measured.** After a restart the deployed binaries and the black box dumps were still there. Stopping QEMU with `tmux kill-session` is as abrupt as a power cut: a file written one second earlier without `sync` was lost the first time and survived the second time, when a `sync` followed. Dumps are `fsync`ed, so they are never in that state.
- **Option (B), kept for real hardware:** a separate disk or partition only for `/data/canary/bb`, which would also survive an image rebuild.

**On real hardware, a black box that survives a power cut would also need:**

- the ring in memory that survives a reset (battery-backed SRAM or a RAM region the startup program reserves and preserves across warm resets), or written straight to non-volatile storage;
- dumps on a power-safe file system (qnx6 is), with `fsync` before publishing them (done);
- the external anchors sent to, and stored on, a machine the target cannot rewrite.

## What guarantees what

- **Safety is the supervisor's job, every 10 ms.**
  - Every AI request has a deadline, and a late, missing or invalid answer hands that very tick to `ctrl_safe`.
  - Nothing the AI does can delay this. It runs at a lower fixed priority, in its own address space, and talks only through bounded message passing.
- **Availability is the job of `model_mgr` + HAM, in about a second.**
  - **Crash:** HAM watches every instance by pid (attached by `model_mgr`) and restarts it when it dies.
  - **Hang:** there is no heartbeat. The supervisor already sees a hang as missed deadlines. After 10 blamed timeouts in a row (100 ms; platform-fault ticks neither count nor break the run), it publishes a kill request. `model_mgr` checks that the pid is a `ctrl_ai` and kills it, and HAM sees the death and restarts it.
  - **Reconnect:** HAM notifies the supervisor of the death by pulse, and the eval thread re-opens the connection within 100 ms. Control returns to the model after the usual 1 s of valid outputs.
  - **Off the safety path:** none of this is needed for safety, because `ctrl_safe` commands from the first late tick.
  - **Measured on QEMU (two runs each):**

| Case | Event | Time from the fault |
| --- | --- | --- |
| hang | ctrl_safe commands | same tick |
| hang | kill request | +110 ms |
| hang | SIGKILL | +1–3 ms later |
| hang | HAM restart | +4–6 ms later |
| hang | reconnect | +100 ms later |
| hang | back on the model | about 1.22 s in total (before: about 3 s, with a 2 s heartbeat detection) |
| crash | ctrl_safe commands | same tick |
| crash | HAM death pulse | 0–6 ms |
| crash | reconnect | 100 ms |
| crash | back on the model | about 1.10 s in total |

**Known limit of V1 on QEMU.** QEMU emulates the x86 CPUs in software here (TCG). Now and then it pauses the virtual CPU that runs a model for a few milliseconds while the supervisor's CPU keeps running. The supervisor wakes up on time and its 3 ms deadline fires on time, so it cannot tell this pause from a model that is too slow, and it blames V1. Measured: up to 6.5 ms inside `ctrl_ai` for a microsecond inference, and 1 false rollback in 35 runs.

- **The failure is conservative.** The worst outcome is a false rollback to the previous model, or a model rejected in shadow.
- **Authority and plant safety are not affected.** The late tick is commanded by `ctrl_safe`, as for any late answer.
- **Diagnostics.** Each `ctrl_ai` reply carries its internal service time, and the first reply after a blamed V1 logs how long the late request took inside the model.
- **On real hardware** this is validated with the `hw` platform profile and `target/tools/timerlat`.

**Limit of rule (b).** It uses the plant model's one-step prediction. In this simulation that prediction is exact, because the plant and the supervisor's twin share the same code. With a real plant it would carry model error (parameters, friction, actuation delay), and (b) would need a margin sized to the measured prediction error.
