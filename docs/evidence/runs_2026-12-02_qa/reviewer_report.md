# Canary safety-core review (read-only)

Scope: target/supervisor, common/*, ctrl_safe, actuator_drv (loopback), plant_sim, model_mgr, blackbox, target/lib. ctrl_ai treated as an adversary (any unprivileged process). Nothing was built or run on the target; QNX kernel behaviour is cited from the SDP 8.0 docs as quoted in the code itself.

Overall: the 10 ms loop is well protected. guilty is always a subset of viol, so a blamed AI output is never applied, and the AI-caller design bounds the loop's wait even against a hostile server. The weak points are the eval thread and model_mgr, which still talk to untrusted servers with no effective deadline, and a few gaps in the lifecycle logic that let a model skip probation or escape rule (c).

## Findings

### R1 (high): the eval thread and model_mgr can be blocked forever by an untrusted ctrl_ai
- **Where:** `target/supervisor/eval.c:118` (ask_ai → ipc_send_deadline); `eval.c:176`, `:229`, `:505` (name_open); `target/model_mgr/main.c:238` (instance_pid), `:355` (warm_up name_open); `target/lib/ipc.c:195-204`.
- **What is wrong:** only the 10 ms loop is protected by the busy-tolerant caller threads.
  - The eval thread sends live, twin and verdict requests to the shadow and active instances directly. It relies on TimerTimeout, which does not release a REPLY-blocked client when the server's channel has `_NTO_CHF_UNBLOCK`. The code's own comment in ipc.c:103-105 says so, and the AI creates its own channel.
  - `name_open()` sends `_IO_CONNECT` to the AI server and waits for its reply with no deadline at all. This happens in eval housekeeping, in `shadow_take_request`, and in model_mgr's single resmgr thread.
- **Trigger:** a hostile instance creates its channel with `_NTO_CHF_UNBLOCK` and never replies. Or, more simply, it receives the `_IO_CONNECT` of a (re)open and never replies. Being deployed as a shadow is enough.
- **Consequence:** the eval thread is stuck permanently. That means:
  - no more rule (c) verdicts, so a probation model is never rolled back by (c);
  - no promotion or rejection;
  - no SUP-8 reconnects: after the active instance is restarted by HAM, the supervisor stays in SAFE forever;
  - HAM-2 pulses are not processed;
  - `req_shadow` is never consumed, so every later deploy gets EBUSY (and leaks an instance, see R11);
  - `eval_stop()`'s pthread_join hangs at shutdown.

  In model_mgr, `/dev/canary/*` (including rollback) stops answering. Plant safety is kept, because authority stays in the loop.
- **Confidence:** confirmed that there is no deadline on these paths. The blocking semantics come from the QNX docs and were not exercised.
- **Fix hint:** route every AI-facing call (including the connect) through a worker thread with a busy flag, as ai_call.c does. Add a progress watchdog on the eval thread (main checks that `em.tick` advances).

### R2 (high): promoting during probation turns an unproven model into STABLE and discards the last proven one
- **Where:** `target/supervisor/main.c:278-290` (promote), `:267-270` (rollback sets `life = STABLE`); `eval.c:472-488` (no check on the active model's lifecycle); model_mgr `do_deploy` (no check).
- **What is wrong:** a shadow can be promoted while the active model is still on probation. `promote()` marks the old standby (the last STABLE model) dead, so MM-3 reaps it after about 2 s, and makes the probation model the standby. If the new model is then rolled back, `rollback()` restores that probation model with `life = CANARY_LIFE_STABLE` without it ever finishing T_prob.
- **Trigger:**
  1. v4 is promoted (probation, 20 s).
  2. v5 is deployed within about 10 s and passes its 10 s shadow while v4 is still on probation.
  3. v5 is promoted; v2 is marked dead and reaped.
  4. Any guilty violation of v5 rolls back to v4, now STABLE.
  5. The demo kick then only causes SAFE and recovery to v4, never a rollback.
- **Confidence:** confirmed by reading.
- **Fix hint:** refuse or delay promotion (or SET_SHADOW) while `life == PROBATION`. Alternatively, keep the standby's own lifecycle and restore it.

### R3 (medium): a failed seqlock read leaves a torn plant state that the loop then uses; plant freshness is never checked
- **Where:** `common/canary_shm.h:266-281` (memcpy straight into dst); `target/supervisor/main.c:351-354`.
- **What is wrong:** `canary_seq_read()` copies into the caller's buffer on every attempt. After 8 failed tries, `s->st` holds a mix of two plant ticks, and main.c only increments `stale_state` and goes on using `s->st.x` for authority, blame (b)/V4, u_safe and the excursion job. Separately, nothing checks that `st.tick` or `st.t_ns` advances. If plant_sim dies, the mapping stays valid and the loop keeps validating the AI against a frozen state.
- **Trigger:** on 2 vCPUs, the plant_sim writer is preempted (QEMU vCPU descheduled) inside `publish()`. The reader's 8 retries take nanoseconds and all fail, and the first one copied half-new data.
- **Consequence:** a non-physical x_k. This can cause a spurious guilty V4 (rollback in probation), a spurious excursion job, or a wrong in_env decision.
- **Confidence:** confirmed by reading; the frequency is not measured.
- **Fix hint:** read into a temporary and commit it only on success. On failure, keep the last good state, mark the tick as a platform fault (no blame), and treat a non-advancing `st.tick` as stale.

### R4 (medium): a shadow can be promoted while its own rule (c) verdict is still pending
- **Where:** `eval.c:472-488` (shadow_criterion); `eval.c:342-347` (task dropped once `g_shadow = -1`); `eval.c:544`.
- **What is wrong:** `shadow_criterion()` does not check for a queued `TASK_VERDICT` on the shadow or for x_k in E. After promotion, `g_shadow = -1`, so the pending verdict task fails the `alive` test and is silently popped.
- **Trigger:** an excursion (kick) less than about 12 ticks before W_eval elapses with `rollouts_n >= n_min`. The active verdict and the shadow verdict take about 100/19 ticks each.
- **Consequence:** a model that would be GUILTY by (c), like v4 under 22 N, is promoted. This breaks the promotion criterion, which requires "0 blamed violations (a, b, c)".
- **Confidence:** confirmed by reading.
- **Fix hint:** do not promote while a verdict task for `g_shadow` is queued or while `!td.in_env`.

### R5 (medium): probation can expire while a rule (c) verdict on the active model is pending
- **Where:** `main.c:305` and `main.c:541-546`.
- **What is wrong:** the rollback condition is evaluated when the verdict arrives (`life == PROBATION`), not when the excursion happened. The verdict comes from the prio-25 eval thread a few ticks later at best, and arbitrarily later under load.
- **Trigger:** an excursion in the last ~100 ms of T_prob, or the eval thread being starved. The model becomes STABLE, and the later GUILTY verdict only logs "active model is STABLE, no rollback".
- **Confidence:** confirmed by reading.
- **Fix hint:** carry the job tick in the verdict mailbox and compare it with `prob_start_tick + T_PROB`, or hold the STABLE transition while a verdict for the active model is pending.

### R6 (medium): the AI can tell evaluation from command and game shadow, twin and (c)
- **Where:**
  - `eval.c:353` and `model_mgr/main.c:360`: requests carry `CANARY_CTRL_F_TWIN`.
  - `eval.c:325-330` and `rules.c:290`: twin timeouts are "inconclusive" and not counted.
  - `ipc.c:208`: /canary_sup and /canary_eval are 0644, so they expose `life` and `shadow_state`.
  - The client thread id also tells the eval thread apart from the ai_call threads.
- **What is wrong:** an adversarial ctrl_ai can return LQR-like outputs, or deliberately miss the deadline, on TWIN requests only. That makes its failing rollouts inconclusive, gets it past `r_min`, and means it never receives a GUILTY (c) verdict. It can also behave well until it reads (or times) the end of probation.
- **Consequence:** the lifecycle guarantees (shadow, probation, rule (c)) can be defeated by the untrusted process. Per-tick authority (V1–V4, outside E) still protects the plant.
- **Confidence:** confirmed by reading. That an unprivileged process can still open the 0644 shm, by freeing fd 0 under `RLIMIT_NOFILE=4` and with secpol allowing it, is plausible but not verified.
- **Fix hint:** do not reveal TWIN to the AI. Count twin timeouts as failures (or rate-limit how many are inconclusive). Make the shm 0640 or root-only.

### R7 (medium): name_open() inside the 10 ms loop has no deadline
- **Where:** `main.c:208-215`, called every tick at `main.c:344-345` once a ctrl_safe or actuator link is lost.
- **What is wrong:** after ESRCH, the loop calls `name_open()` once per second. That involves procnto path resolution plus an `_IO_CONNECT` to the newly registered server, with no TimerTimeout. This breaks the project's real-time rule (no blocking call without a deadline in the loop) and the "loop never calls the name server" claim in sup.h.
- **Trigger:** ctrl_safe or actuator_drv restarts and registers its name, but is slow to reach `MsgReceive()` or hangs before it.
- **Consequence:** the loop is blocked, so no actuator command is sent. The plant goes STALE with u = 0 after 30 ms and the pendulum falls.
- **Confidence:** plausible; how long it blocks depends on the restarted server.
- **Fix hint:** reopen these links from a helper thread (as SUP-8 does for AI slots) and publish the coid atomically.

### R8 (medium): a model file is not pinned between validation and every (re)load
- **Where:** `model_mgr/main.c:404` (validate the path), `:311` (spawn the same path), `:321-326` (HAM restart line re-execs the same path on every death), `:408-410` (deploy reuses a running instance by version name).
- **What is wrong:** the file is validated once by path and re-read on every HAM restart, so any later change to it is loaded with no shadow or probation. SUP-8 auto-reconnect then gives the new weights command after the hysteresis. Separately, deploying a different file named `vN.cnry` while `vN` already runs evaluates the old instance and reports the new file as deployed.
- **Trigger:** the file at the deployed path (deploy accepts any realpath, e.g. /tmp) is replaced, and the active instance then crashes or is hang-killed.
- **Confidence:** confirmed by reading; exploitability depends on the file's permissions.
- **Fix hint:** copy the model into a root-only directory at deploy time, or pass its SHA-256 to ctrl_ai/canary_exec and verify it on load. Refuse a reuse when the file's hash differs.

### R9 (low): rule (c) jobs and verdicts can be lost without a trace
- **Where:** `eval.c:379-381` (TASKQ = 4, a full queue silently drops the push); `eval.c:394-411` (2 tasks per excursion); `main.c:397-402` (a single job_t mailbox).
- **What is wrong:** jobs and verdict tasks can be dropped without any counter or event.
- **Trigger:**
  - Three excursions within about 12 ticks (the state oscillating around E's boundary after a kick): the third's verdicts are dropped.
  - Two excursions between eval wake-ups (eval starved): the first job is overwritten.
- **Consequence:** a model on probation that was guilty in that excursion is never judged.
- **Confidence:** confirmed by reading.
- **Fix hint:** count drops (event, black box), or give the active model's verdict priority over the shadow's.

### R10 (low): a platform-fault tick suppresses all blame, including V2, V3 and V4
- **Where:** `common/rules.c:242-246`.
- **What is wrong:** rule (a) of the design says V2 is always blamed. V2, V3 and V4 are pure functions of x_k and u and do not depend on the supervisor's lateness, yet they are forgiven in platform ticks.
- **Trigger:** under TCG, about 14% of ticks are platform faults. A NaN or out-of-range output in such a tick neither rejects a shadow nor rolls back a probation model. Authority is unaffected.
- **Confidence:** confirmed. Whether this contradicts the spec depends on reading "ese tick no se le culpa a nadie" as covering V2.
- **Fix hint:** apply the platform exemption only to V1.

### R11 (low): a failed deploy leaks the spawned ctrl_ai and its HAM entity
- **Where:** `model_mgr/main.c:433-451`.
- **What is wrong:** when `warm_up`, `raise_instance` or `SET_SHADOW` fails (EBUSY whenever `req_shadow` is pending, see R1), the function returns without detaching HAM or killing the process. The instance has `had_role = 0`, so MM-3 never reaps it, and HAM restarts it if it dies.
- **Consequence:** each failed deploy leaves a ctrl_ai running for good.
- **Confidence:** confirmed by reading.
- **Fix hint:** on any failure after spawn, run `ham_ext_detach` and kill the process.

### R12 (low): the supervisor's own channel is not fixed-priority
- **Where:** `main.c:746`.
- **What is wrong:** the main thread inherits the sender's priority, e.g. model_mgr at 30, while it handles `on_command`. ROLLBACK does `rollback()`, slog2 and SHA-256 at that priority, where threads at 31–54 can preempt it. That delays the next tick and makes it a platform fault, which suppresses blame.
- **Confidence:** plausible. It depends on QNX's boosting of the receiver when the tick pulse is pending.
- **Fix hint:** add `_NTO_CHF_FIXED_PRIORITY`.

### R13 (low): the main→eval wakeup can be lost
- **Where:** `main.c:622-624`.
- **What is wrong:** `eval_waiting` is cleared by atomic_exchange before `MsgSendPulse()`, whose return value is ignored. If the pulse cannot be queued (EAGAIN), the eval thread never wakes again, with the same effects as R1.
- **Confidence:** plausible (rare).
- **Fix hint:** on failure, restore `eval_waiting = 1`.

### R14 (low): NaN gaps on the safe path and in the plant
- **Where:** `main.c:388-389` (the u_safe clamp lets NaN through); `rules.c:180-185` (rules_lqr(NaN) returns NaN); `plant_sim/main.c:110` (the CRASHED test is false for NaN); `plant_sim/main.c:212` (kick force is only checked with isfinite, magnitude unbounded).
- **What is wrong:** a NaN can reach u_applied, and a NaN plant state is never flagged CRASHED.
- **Trigger:** a root client sends a PLANT_KICK of 1e300 N. The plant becomes NaN and is never marked CRASHED. The supervisor's local LQR fallback then sends NaN, which the plant maps to 0.
- **Mitigation:** ctrl_safe returns 0 for a non-finite x, and the plant drops a non-finite u.
- **Confidence:** confirmed by reading; the path is root-only.
- **Fix hint:** use `!isfinite || > limit` tests, and bound the kick force in plant_sim.

### R15 (low): servers do not check message length
- **Where:** `main.c:799-800` (on_command); `plant_sim/main.c:195-220`; `actuator_drv/main.c:74-79`; `ctrl_safe/main.c:174-176`; `model_mgr/main.c:523-527`.
- **What is wrong:**
  - The 256-byte receive buffer is cast to the message struct without checking `info.msglen`. A short message is parsed with stale bytes from the previous message.
  - In io_write, `srcmsglen - offset - sizeof(io_write_t)` can underflow, and `resmgr_msgget`'s return value is not compared with nbytes, so uninitialised stack bytes get parsed.
- **Confidence:** confirmed by reading; root-only clients (ISO-2).
- **Fix hint:** check `info.msglen >= sizeof(struct)`, and use the byte count msgget returns.

### R16 (low): black-box event dumps can be postponed forever and lose their trigger
- **Where:** `blackbox/main.c:254-274` and `:137`.
- **What is wrong:** every new trigger extends `pend_until` by 500 records.
- **Trigger:** triggers less than 500 records apart, e.g. a ctrl_ai crash-looping under HAM (LOST and HAM events every 100–200 ms).
- **Consequence:** the event dump is postponed indefinitely. When it is finally written, the 4000-record cap drops the oldest records, which include the first trigger and its 10 s pre-window. Also, if head ever goes backwards (ring re-initialised), `head - seen` underflows at line 250 and scanning stops for good.
- **Confidence:** confirmed by reading.
- **Fix hint:** cap the extension (always dump at first trigger + 500, then start a new window), and reset `seen` when `head < seen`.

### R17 (low): the hang-kill request is issued only once per streak
- **Where:** `main.c:462-466`.
- **What is wrong:** the request is sent only on `hang_streak == 10`. It is never repeated if model_mgr drops it:
  - `hang_pid = 0` when the slot pid is unknown (`ConnectServerInfo` failed, `main.c:463-464`);
  - model_mgr restarted, and its `first` pass skips the request (`model_mgr/main.c:697-700`).
- **Consequence:** the hung STABLE instance is never killed and the system stays in SAFE.
- **Confidence:** confirmed by reading.
- **Fix hint:** re-request every N blamed timeouts.

### R18 (low): ENOTCONN is blamed on the model
- **Where:** `ai_call.c:138` and `rules.c:208`.
- **What is wrong:** when the slot's coid is -1, the error is ENOTCONN, and it is blamed as V1 at once. This happens when the start-up `name_open` failed (`main.c:736`, e.g. the AI is not registered yet) and during every ≥100 ms SUP-8 reconnect window. That is the supervisor's own connection state, and §4.5 lists only ETIMEDOUT, ESRCH and EBADF.
- **Consequence:** inflated `v1_blamed` and `guilty[A]` counters, and blamed SAFE events, which are black-box triggers.
- **Confidence:** confirmed by reading.
- **Fix hint:** treat ENOTCONN as "no blame".

### R19 (low): spawn and shared-memory hygiene
- **Where:** `model_mgr/main.c:286`, `:290-298`; `ipc.c:226-235`.
- **What is wrong:**
  - The child's log is opened as root with `O_CREAT | O_TRUNC` and without `O_NOFOLLOW`, then handed to the uid-1001 child as stdout/stderr. A symlink planted in `<dir>/log` would give the AI a writable fd to any root file (this depends on the directory's permissions).
  - The return values of the `posix_spawnattr_set*` calls (including setcred) are not checked.
  - `ipc_shm_open_ro` maps `sizeof(canary_shm_t)` without checking the object's size or magic. The supervisor maps /canary_plant on its first tick; if plant_sim has not yet run ftruncate, that is a possible SIGBUS.
- **Confidence:** plausible.
- **Fix hint:** add `O_NOFOLLOW`, check the return values, and use the `_size` variant.

## Checked and found correct
- **Seqlocks** (canary_shm.h, sup.h): the fence placement is the standard pattern and correct on x86-64 TSO and with C11 fences (formally a data race on the memcpy). Retries are bounded. Even-sequence and zero-sentinel handling are fine (wrap only after about 248 days).
- **SPSC event queue** (evq): acquire/release pairing is right, uint32 wrap is safe (EVQ_N = 64 divides 2^32), full and empty are handled, and the drain is bounded at 64 per tick.
- **ai_call protocol:**
  - request fields are written before `busy = 1` and the pulse (a kernel call, so a barrier);
  - results are published by `res_seq` with release/acquire, and stale DONE pulses are rejected by seq;
  - no double post per slot;
  - the deadline is absolute across EINTR and stale pulses;
  - 4 caller threads for 4 slots, at most one busy per slot, so a free caller always exists;
  - private channels are `_NTO_CHF_FIXED_PRIORITY`.
- **Authority:** `guilty ⊆ viol` in rules_check, so a blamed output is never applied. A rollback in probation for (a) or (b) happens in the same tick with u_safe applied. Outside E, ctrl_safe always commands. Recovery requires 100 valid ticks with V < c_in, including bumpless V3.
- **Mailboxes:** `promote_slot` (CAS) and `guilty_c_slot` are consumed by main within one tick. `tasks_purge()` on slot free prevents slot-index ABA in the task queue. The SET_SHADOW request handoff ordering is correct.
- **NaN from the AI:** `!isfinite` gives V2, `rules_in_env` and `at_limits` are written NaN-safe, and rollouts fail on a NaN u.
- **cnry_parse:** layers ≤ 4, dims 1..64, a length check before every read, trailing bytes rejected, finite weights, std > 0, CRC; model_mgr reads at most 256 KB (EFBIG beyond).
- **Numbers:** histogram indices are bounded (rtt bin ≤ 140, late 0..5, ai_rtt 0..6). No out-of-range float-to-int conversions found. Counters are 64-bit (the u32 rtt_hist would wrap after about 497 days).
- **Black box:** append and read (invalidate, fill, seq, then head); chain continuation after a supervisor restart; 0600 ring; dumps written as tmp + fsync + rename with 0600/0700 permissions. bb->n is validated with bb_valid before use.
- **ISO-2:** every named Canary channel checks euid 0 on non-pulse messages. Pulses rely on `PROCMGR_AID_CONNECTION` being denied to ctrl_ai (not verified on target). ctrl_ai's channel is fixed-priority and created without `_NTO_CHF_UNBLOCK` (benign build).
- **Loop budget and deadlines:** every MsgSend in the loop goes through `ipc_send_deadline`, whose TimerTimeout return is checked. D_safe + D_ai + D_act = 7 ms < 10 ms. The ctrl_safe failure falls back to the local LQR.
- **Strings:** `valid_ver`, `ver_copy` and `canary_event_push` always NUL-terminate, and versions in shm, logs and the HAM entity names are sanitised.
- **Supervisor restart:** model_mgr ignores old hang requests (`first`, and `hang_seq` going backwards), and the hang killer checks that `/proc/<pid>/exefile` is ctrl_ai.

Note: `git status` shows an untracked `docs/evidence/runs_2026-12-02_qa/` that this review did not create. No repository file was modified.

