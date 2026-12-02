# SUP-2: the loop never blocks on the AI (AI caller threads), QEMU/KVM, 2026-12-02

## Problem

`2026-12-02_tmo_root_cause.md`: a `TimerTimeout` deadline on `MsgSend()` does not release the
client while the request has woken a RECEIVE-blocked, fixed-priority server thread that cannot
run. ctrl_ai is exactly that kind of server (FIFO 20, `_NTO_CHF_FIXED_PRIORITY`).

Before the fix, in the deployed configuration with one FIFO 40 load per CPU:
- the supervisor's loop stayed blocked for 2.2 s;
- the plant went 218 ticks without a command.

## Design (`target/supervisor/ai_call.c`)

- **The loop never sends to an AI.**
  - Each AI slot (4) has a caller thread at FIFO 54 (`prio.supervisor_ai_call`).
  - The thread waits for a pulse on a private channel and does the `MsgSend()` to the AI,
    with its own `TimerTimeout(D_ai)`.
- **The loop waits only on its own channel.**
  - It posts the request with `MsgSendPulse()`, which never blocks.
  - It then waits for the result on another private channel of its own, with
    `TimerTimeout(_NTO_TIMEOUT_RECEIVE | TIMER_ABSTIME)` up to D_ai.
  - Nothing outside the supervisor takes part in that wait, so the deadline holds. When it
    expires, the tick goes on with `u_safe`: V1, authority to ctrl_safe in the same tick, as
    before.
- **A caller still blocked on an earlier request makes its slot busy.**
  - The loop does not send again, and counts the tick as a timeout (V1) of that model.
  - That goes on until the call returns, or until model_mgr kills the instance after
    `ham.hang_kill_v1` blamed V1 (HAM-1).
  - Such ticks are never classified as platform faults. The new counter `ai_caller_busy` is
    in `canary_stat`.
- **Late results are discarded.** A result that arrives after the loop gave up carries an old
  sequence number.
- **One caller per slot.** A stuck model never delays another one, for example the standby
  after a rollback.
- **Why not request by pulse + reply through shm.** The AI (uid 1001) would have to pulse a
  root-owned channel of the supervisor. That needs `PROCMGR_AID_CONNECTION` and a connection
  from the untrusted side into the trusted one, which is exactly what ISO-1/ISO-2 remove. It
  would also change ctrl_ai's protocol. With caller threads, ctrl_ai and its channel stay as
  they are.

## Verification

**`test_tmo_starved.sh` case E** (`runs_2026-12-02_aicall/test_tmo_starved_after.txt`):
whole Canary, v2 active, nothing pinned, one FIFO 40 load per CPU (2) for 3 s.

| | Before (same configuration, `deployed_two_loads.txt`, 2 s) | After (two runs, 3 s) |
| --- | --- | --- |
| plant ticks without a command | **218** | **0 / 0** |
| supervisor's longest period | 2,199,384 µs | 10,502 / 10,285 µs |
| overruns | 1 | 0 / 0 |
| ticks with the AI caller busy (V1, ctrl_safe commands) | — | 299 / 300 |
| plant | — | `flags=OK`, PASS |

**QNX-3 matrix** (`test_qnx3_inherit.sh`, AI and ctrl_safe pinned to CPU 0, 3 s hang;
`runs_2026-12-02_aicall/qnx3_matrix_after.txt`). Plant ticks without a command:

| Channel | Load | Before | After | Hung AI after |
| --- | --- | --- | --- | --- |
| fixed priority | no | 0 | 0 | 20f RUNNING |
| fixed priority | FIFO 40 on CPU 0 | 402 | **0** | 20f READY |
| inherited | no | 298 | **0** | 54f RUNNING |
| inherited | FIFO 40 on CPU 0 | 298 | **0** | 54f RUNNING |

Without `_NTO_CHF_FIXED_PRIORITY`, the hung AI now inherits the caller's 54, not the loop's 55.
- ctrl_safe still serves the loop at its inherited 55, so the loop survives.
- But a hung AI at 54 takes a whole CPU away from everything below 54: ctrl_safe between
  requests, the blackbox, model_mgr and the eval thread.
- So the fixed-priority channel is still necessary. The caller threads are what make the
  deadline hold.

**`tmo_minimal`** (no Canary) is unchanged. It documents the kernel behaviour that the design
avoids.

## Regression (KVM, kvm profile)

Same build (b0aec16), deployed on QEMU/KVM, v2 active, nothing pinned.

| Batch | Result |
| --- | --- |
| 20 × `test_sup56.sh` (17 checks each) | 20/20 PASS. v4 rolled back by rule (c) in 19 runs and by rule (b) in 1. 0 V1 blamed on a good model, 0 platform faults, 0 AI timeouts. 1 AI reply ≥ 1 ms over the 20 runs (~67,000 replies), 0 ≥ 2 ms. |
| 10 × `rec_demo.sh` | 10/10 v4 rolled back by rule (c), guilty a/b/c = 0/0/1. Dashboard events 9/9 sent in every run. v1_blamed 0, platform faults 0. |

So moving the send out of the loop did not change the decision module's verdicts, and it added
no deadline misses.

Raw data:
- `runs_2026-12-02_aicall/test_sup56_20runs.txt`
- `runs_2026-12-02_aicall/rec_demo_10runs.txt`
