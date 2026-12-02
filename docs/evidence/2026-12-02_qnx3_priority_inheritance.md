# QNX-3: the priority-inheritance trap, measured (QEMU/KVM, 2026-12-02)

Platform: QNX 8.0 x86_64 on QEMU/KVM, 2 vCPUs, platform profile `kvm`. Raw output is in
`runs_2026-12-02_qnx3/`.

## Set-up

`target/scripts/test_qnx3_inherit.sh fixed|inherit load|noload [hang_s]`:

- **The AI** is `fake_ai -n test`, which has the same channel flags as `ctrl_ai`; `-I` removes
  `_NTO_CHF_FIXED_PRIORITY`. It is the active model (`SUP_ARGS="-a test"`).
- **On CPU 0:** the AI (FIFO 20), `ctrl_safe` (FIFO 50, `on -C 0`), and with `load` a
  CPU-bound shell loop at FIFO 40. The load sits at an intermediate priority: above the AI,
  below `ctrl_safe`.
- **Not pinned:** the supervisor (55) and the plant (60), which can use either CPU.
- **Sequence:** the load starts (t = 0), the AI hangs inside a request at t = 1 s, it is
  released and the load is stopped at t = 4 s, and the counters are read at t = 5 s.
- **Metrics:**
  - plant ticks without a fresh command (`stale_ticks`), i.e. ticks in which the control loop
    was lost;
  - the supervisor's longest period;
  - the priority and state of the hung AI thread (`pidin`).

  The supervisor's miss counters only move once the supervisor gets control back, so they
  undercount a stall.

## Result: three repetitions per case, identical

| Channel | Load at 40 | Hung AI (pidin) | Plant ticks without a command (5 s window) | Supervisor max period | AI timeouts |
| --- | --- | --- | --- | --- | --- |
| `_NTO_CHF_FIXED_PRIORITY` | no | `20f RUNNING` | **0 / 0 / 0** | 10.19 / 10.34 / 10.23 ms | 302 (one per tick) |
| inherited (QNX default) | no | **`55f RUNNING`** | **298 / 298 / 299** | 3.007 / 3.009 / 3.012 s | 1 |
| `_NTO_CHF_FIXED_PRIORITY` | yes | `20f READY` (never runs) | **402 / 402 / 402** | 4.035 / 4.039 / 4.041 s | 1 |
| inherited (QNX default) | yes | **`55f RUNNING`** | **298 / 298 / 298** | 2.999 / 3.004 / 3.005 s | 1 |

## What it shows

1. **The trap is real, and it is worse than lost `ctrl_safe` deadlines.**
   - Without `_NTO_CHF_FIXED_PRIORITY`, the hung AI spins at the supervisor's 55. On its CPU,
     `ctrl_safe` gets the supervisor's next message and inherits 55 too. The AI got there first
     and FIFO does not preempt at equal priority, so `ctrl_safe` never runs.
   - The supervisor stays blocked on `ctrl_safe` for the **whole hang** (3 s). Its 2 ms
     deadline does not fire; see finding 3.
   - The plant goes 300 ticks without a command. That is the whole control loop lost, not one
     missed deadline.
2. **With the flag and no other load, the hang is harmless.**
   - The hung AI stays at 20, and `ctrl_safe` preempts it.
   - Every tick the AI times out at ~3.8 ms (302 timeouts) and the supervisor commands with
     `u_safe`.
   - The plant never misses a command, and the longest period is 10.3 ms.
   - This is the contrast QNX-3 asks for.
3. **New finding: with the flag, an intermediate-priority load still stalls the supervisor,**
   even before the AI hangs.
   - The supervisor's message wakes the AI thread, which was RECEIVE-blocked: it becomes
     `READY` at its fixed 20 and `pidin` shows the supervisor `REPLY`-blocked on it. The
     FIFO 40 load owns CPU 0, so the AI never runs.
   - The **`TimerTimeout` deadline (3 ms) does not unblock the supervisor until the AI thread
     runs.** Here that happens when the load ends: 4 s with no tick, and the plant is
     uncommanded.
   - The hang (SIGUSR1) never even takes effect, because the AI never runs.
4. **Isolated with a minimal probe** (`test_tmo_starved.sh`: `canary_tmoprobe` at FIFO 55
   sends to `fake_ai` on CPU 0 with a 3 ms deadline):

   | Case | MsgSend returns after |
   | --- | --- |
   | A: fixed priority, idle | 48–125 µs, ok |
   | B: fixed priority, FIFO 40 load on the server's CPU | **1.72 s**, ETIMEDOUT, when the load ends |
   | C: inherited priority, the same load | 14–73 µs, ok (the server runs at 55 and preempts the load) |
   | D: fixed priority, the server already received and ran (hung), then the load | 3.3–4.0 ms, ETIMEDOUT |

   - So the deadline holds when the client is SEND-blocked, or when the server thread has
     already run with the message.
   - It does **not** hold while the server thread has been made READY by the message and has
     not run yet. This is consistent with the receive (the message copy) being completed by the
     receiving thread itself.
   - The 8.0 docs don't say so. The `MsgSend()` page says the transfer to a RECEIVE-blocked
     thread "occurs immediately", and the `TimerTimeout()` page names `_NTO_CHF_UNBLOCK` as the
     only exception, which neither channel uses. Treat this as observed behaviour of this QNX
     8.0 build, reproducible with the script.
5. **It also reaches the deployed configuration.** That is the real `ctrl_ai` v2 active,
   nothing pinned, kvm profile (`deployed_two_loads.txt`):
   - one unpinned FIFO 40 load for 2 s: the AI runs on the other vCPU, **0** ticks without a
     command;
   - two loads, one per vCPU: the supervisor blocks **2.2 s** on the starved AI, and the plant
     goes **218** ticks without a command.

   Any CPU-bound thread between priorities 21 and 54 that holds every CPU the AI may use
   stretches the AI deadline to "3 ms or until the AI gets a CPU, whichever is later".

## Conclusion

- `_NTO_CHF_FIXED_PRIORITY` is **necessary**. Without it, a hung AI takes the loop down with
  it, because it spins at 55.
- On this QNX 8.0 build it is **not sufficient**. A deadline on a synchronous `MsgSend()` to a
  low-priority server only holds while nothing between the two priorities starves that
  server's CPUs.

Possible fixes (a decision for the human, not implemented):

- the supervisor never REPLY-blocks on the AI: request by pulse, reply through shared memory
  plus a pulse, and the supervisor waits on its own channel with the deadline;
- the AI call moves to a separate thread, and the loop waits for it with a deadline;
- a CPU reserved for the AI, so no other runnable thread can sit between 21 and 54 there.

## Reproduce

```sh
make deploy
ssh qnx-kvm 'sh /data/canary/scripts/test_qnx3_inherit.sh fixed noload 3'    # and inherit / load
ssh qnx-kvm 'sh /data/canary/scripts/test_tmo_starved.sh'
```

Every load in both scripts is also killed by a FIFO 45 watchdog. **Caution:** if CPU-bound
FIFO loads are left on every vCPU, the guest stops answering ssh (sshd runs at 10), and only a
QEMU restart recovers it. That happened once while writing this.
