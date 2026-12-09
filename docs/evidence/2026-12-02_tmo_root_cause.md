# Root cause: a `TimerTimeout` deadline that does not hold (QEMU/KVM, 2026-12-02)

Follow-up to `2026-12-02_qnx3_priority_inheritance.md` (finding 3), isolated outside Canary.

## The channel of `ctrl_ai`

- `ctrl_ai` creates it with
  `ChannelCreate(_NTO_CHF_DISCONNECT | _NTO_CHF_COID_DISCONNECT | _NTO_CHF_FIXED_PRIORITY)`
  (`target/ctrl_ai/main.c`, `ipc_server_attach()` in `target/lib/ipc.c`). `name_attach()`
  receives a dispatch built on that channel, so it adds no flags of its own.
- On the target, with Canary running, `pidin -p ctrl_ai channels` gives:

  ```
  00000001: flags 00000049 PulseQ 0 SendQ 0 ReceiveQ 1 ReplyQ 0 Type -
  ```

- `0x49` = `_NTO_CHF_FIXED_PRIORITY` (0x1) | `_NTO_CHF_DISCONNECT` (0x8) |
  `_NTO_CHF_COID_DISCONNECT` (0x40); the values are from the `pidin` page of the 8.0 docs.
- **There is no `_NTO_CHF_UNBLOCK` (0x2).** `ctrl_safe` has `0x48`, the same flags without
  the fixed priority.

## The minimal test

`target/tools/tmo_minimal.c` (no Canary code):

- **Server:** a forked process at FIFO 20 that receives on a channel with exactly those flags
  (`0x49`).
- **Client:** FIFO 55, sending with
  `TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, 3 ms)`.
- **Loads:** one FIFO 40 thread pinned to each CPU (2 vCPUs), each ending by itself after
  1.5 s.
- **Probe:** in case D, a FIFO 50 thread reads both threads' state halfway through with
  `devctl(DCMD_PROC_TIDSTATUS)`. Spawning `pidin` does not work there: creating the process
  starves too.

Three runs (`runs_2026-12-02_qnx3/tmo_minimal_3runs.txt`):

| Case | Phase of the client when the deadline expires | MsgSend returns after (3 runs) |
| --- | --- | --- |
| A: no load, server idle | — | ok, 47–48 µs |
| B: server busy with another request, loads on every CPU | **SEND** (queued) | ETIMEDOUT, 3.33 / 3.39 / 3.44 ms |
| C: server received, ran, and is blocked in `nanosleep()`; loads from +1 ms | **REPLY**, the server already ran | ETIMEDOUT, 3.13 / 4.07 / 3.31 ms |
| D: loads on every CPU, then the request to the idle server | **REPLY**, the server was woken by the message and never ran | ETIMEDOUT, **1497.3 / 1497.5 / 1497.3 ms** (= the load) |
| E: as D, channel without `_NTO_CHF_FIXED_PRIORITY` | — | ok, 14.5–16.1 µs (the server inherits 55) |

Halfway through D, every run shows the same:

```
client main thread: REPLY, priority 55
server thread     : READY, priority 20
```

## Conclusion

- **The deadline holds in the SEND phase, and in the REPLY phase once the server thread has
  run.**
- **It does not hold when the message itself makes a RECEIVE-blocked server thread READY and
  that thread cannot run.**
  - The client is REPLY-blocked and the timer expires, but the client is only released, with
    ETIMEDOUT, when the server thread finally runs (in the test, when the loads end).
  - With priority inheritance the server runs at the client's priority, so the case does not
    arise.
  - `_NTO_CHF_UNBLOCK` is not involved: the channel does not have it.

**Against the 8.0 documentation.**
- The `TimerTimeout()` page names one case where `MsgSend*()` does not unblock: the server
  "has already received the message via `MsgReceive*()`" on a channel with
  `_NTO_CHF_UNBLOCK`.
- The `MsgSend()` page says that with a RECEIVE-blocked receiver "the transfer of data into
  its address space occurs immediately, and the receiving thread is unblocked and made ready
  to run".
- The measured behaviour is a third case that neither page describes. It is consistent with
  the receive being completed in the context of the receiving thread, which the client's
  timeout then has to wait for.
- We could not find this documented, so it is reported as observed behaviour of this QNX 8.0
  build (x86_64, QEMU/KVM), reproducible with one command.

References:
- https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/timertimeout.html
- https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/m/msgsend.html
- https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/channelcreate.html
- https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/p/pidin.html

**Consequence for Canary.** No deadline on a synchronous `MsgSend()` protects the
supervisor's loop from a fixed-priority server that something starves. The fix is a design
change: the loop must never be the thread that does the send. See SUP-2 in [REQUIREMENTS.md](../REQUIREMENTS.md) and the
commit that adds the AI caller thread.

## Reproduce

```sh
make deploy && ssh qnx-kvm /data/canary/bin/tmo_minimal      # ~8 s; Canary must be stopped
```

**Caution:** the loads hold every CPU for 1.5 s per case, so the shell does not answer during
that time.
