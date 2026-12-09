# QNX-1: kernel trace of a switch caused by an AI hang (QEMU/KVM, 2026-12-02)

**What was recorded.** `target/scripts/trace_hang.sh` starts Canary with v2 active. It then
records a 4 s wide-mode kernel trace (`tracelogger -w -k 64 -b 2048`, into `/dev/shmem`). One
second in, it makes v2 hang inside its next request (`echo "v2 hang" > /dev/canary/fault`).
Platform: QNX 8.0 x86_64 on QEMU/KVM, 2 vCPUs, platform profile `kvm`.

**Files.**
- `qnx1_trace/2026-12-02_hang_kvm.kev.xz`: the raw trace. Run `xz -d`; it opens in the System
  Profiler as `.kev`.
- `qnx1_trace/hang_switch_kvm.txt`: the supervisor's main thread, call by call, in the tick
  before the timeout, the tick with it and the tick after. Produced by
  `traceprinter -f … > t.txt; host/trace/kev_switch.py t.txt`.
- `qnx1_trace/hang_switch_kvm.png`: CPU time of each process around that tick
  (`kev_switch.py --png`).

The supervisor's own record of the same run:
`SAFE v2 V1, guilty (a)` at tick 613, `ai_rtt 3792 us`, woke 199 µs late, so it is not a
platform fault. Then:

| Tick | Event |
| --- | --- |
| 622 | model_mgr's hang killer kills the instance (10 blamed V1 in a row) |
| 623 | HAM restarts it (HAM-2 pulse) |
| 633 | the supervisor reconnects |
| 733 | back to the AI after the 100-tick recovery hysteresis |

## The timed-out tick, from the trace

Times are from the supervisor's return from `MsgReceive` (the timer pulse of the tick):

| µs | Supervisor main thread (prio 55) |
| --- | --- |
| 0 | the tick pulse arrives |
| 24 | `TimerTimeout(2000 µs)`, then `MsgSend` to **ctrl_safe** |
| 58 | ctrl_safe replied: **u_safe is already in hand** |
| 61 | `TimerTimeout(3000 µs)`, then `MsgSend` to **ctrl_ai** |
| 65 | REPLY-blocked: ctrl_ai received the request… and never replies (it spins at its own prio 20) |
| 3807 | kernel `TIMER` event: the timeout expires and the kernel unblocks the send |
| 3849 | `MsgSend` returns **-1, errno 260 (ETIMEDOUT)** |
| 3891 | `TimerTimeout(2000 µs)`, then `MsgSend` to **actuator_drv** with **u_safe** |
| 3940 | actuator replied; the supervisor goes back to `MsgReceive` |

- **Same tick.** The plant got u_safe 3.9 ms after the tick started, well inside the 10 ms
  period. No actuator command was missed, and the plant saw no stale input.
- **Next tick.** The `MsgSend` to ctrl_ai stays **SEND-blocked** (`THSEND`): the hung thread
  is not even receiving. It times out the same way, and the supervisor keeps commanding with
  ctrl_safe.
- **The hung AI stays at priority 20.** In the trace it is `THREADY/THRUNNING … priority:20`.
  Its channel has `_NTO_CHF_FIXED_PRIORITY`, so it did not inherit the supervisor's 55 (QNX-3).
  In the PNG it spins without stopping. The supervisor, ctrl_safe, the actuator and the plant
  keep their 10 ms rhythm on the other CPU, and preempt it on its own.
- **3 ms becomes 3.79 ms.** The 3000 µs deadline expired 3745 µs after it was armed. The
  expiry is processed on the next clock interrupt: an `INT_DELIVER` on CPU 0 precedes the
  `TIMER` event. The kernel's timer granularity therefore adds up to one clock period to each
  deadline. It still fits in the tick budget: D_safe + D_ai + D_act + their granularity < 10 ms.

## Pending (not done in this session)

- **A screenshot in the System Profiler** (Momentics/QNX Toolkit). The acceptance asks for it
  and it is a GUI, so a human must take it.
- **The explanation in ARCHITECTURE.md.** Added later: [Reading a switch in the kernel
  trace](../ARCHITECTURE.md#reading-a-switch-in-the-kernel-trace).
