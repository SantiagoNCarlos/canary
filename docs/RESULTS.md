# Canary results

> [!NOTE]
> Every number here was measured on QNX 8.0 x86_64 under QEMU/KVM, with 2 virtual CPUs on an
> Intel i3-4010U laptop CPU, unless a section says otherwise. That is a virtual machine on a modest
> CPU, so read the values as relative magnitudes and as margins against the deadlines, not as
> figures for real hardware.

Each section links to the evidence file with the raw runs and the exact commands.

In short:

- **The same faulty model and the same push:** the pendulum falls in 5 of 5 runs without Canary,
  and in none of the 32 probation runs of the latest regression with it.
- **A hung model costs no control cycle.** The verified controller commands in the same cycle,
  in 10 of 10 hangs, and with load starving the hung model the full system loses 0 cycles (218
  before the caller-thread fix).
- **Wide margins at rest.** The supervisor → model round trip is 207 µs at p99 against a 3 ms
  deadline, and the black box costs 0.13 % of the 10 ms period.
- **KVM is the reference.** QEMU's software emulation works, but its jitter makes the supervisor
  occasionally blame a good model. On KVM that is rare but not zero (1 false rejection in 32
  lifecycle runs of the 2026-12-11 regression). The error is conservative and never puts the
  machine at risk.

## Contents

- [With and without Canary](#with-and-without-canary)
- [How hard a push Canary can absorb](#how-hard-a-push-canary-can-absorb)
- [Timing at rest and during a hang](#timing-at-rest-and-during-a-hang)
- [The priority-inheritance trap and the deadline fix](#the-priority-inheritance-trap-and-the-deadline-fix)
- [KVM against TCG](#kvm-against-tcg)

## With and without Canary

The demo model v4 was trained on the wrong pendulum length. It balances the pendulum at rest,
but it cannot recover from a hard push. I gave it the same 16 N, 100 ms push in two setups
([evidence](evidence/2026-12-02_host2_nocanary.md)):

![Pole angle after the same 16 N push, without and with Canary](media/fig_with_without.png)

<sub>One recorded run of each (2026-12-02 without Canary, 2026-12-13 with it). The strip below
shows who drives with Canary: v4, then the Backup controller (`ctrl_safe`), then v2 after the
rollback. Data:
`docs/evidence/2026-12-02_nocanary_demo.log`, `docs/evidence/2026-12-13_demo_kvm.log`. Script:
`host/docs_figures.py`.</sub>

| Setup | Runs | Outcome |
| --- | --- | --- |
| v4 drives the actuator directly (`rec_nocanary.sh`) | 5 | the pendulum falls in **5 of 5** runs, 1.32–1.37 s after the push |
| v4 on probation under Canary (`rec_demo.sh`), latest full regression | 10 | v4 rolled back in **10 of 10** runs, the pendulum never falls, and the good model is never blamed |

Across the [latest regression](evidence/2026-12-11_regression_verif2.md), 32 runs caught v4 on
probation, and the pendulum fell in none of them. The digital-twin verdict caught it in 31 runs and
the one-step check in 1. Which of the two
fires first depends on where the push lands inside the 10 ms cycle;
[ARCHITECTURE.md](ARCHITECTURE.md#the-checks-authority-and-blame) explains why both are correct.

## How hard a push Canary can absorb

This one is a simulation on the host, with the same dynamics as `common/cartpole.c`, not a run on
QNX. I swept the push from 0 to 40 N, for 100 ms, and recorded the pendulum's peak angle for each
controller ([evidence](evidence/2026-11-23_ai4_kick_sweep.md)):

![Peak pole angle against push force, with an X at each controller's first failing push: v4 alone fails from 10.75 N, v4 under Canary survives up to 21 N, the verified controller (the dashboard's Backup controller) and v2 up to 24.25 N](media/fig_push_sweep.png)

<sub>A run fails if the pole falls or the cart reaches the end of its track (±2.4 m); the ✕ marks
the first failing push and the line is faded after it. Data: `docs/evidence/2026-11-23_kick_sweep.csv`,
from `host/train/kick_sweep.py`. Script: `host/docs_figures.py`.</sub>

- The verified controller, and the good model v2, recover from pushes up to 24.25 N.
- v4 alone drops the pendulum from 10.75 N.
- v4 under Canary survives up to 21 N. v4 keeps commanding for the first cycles of the push, until
  the state leaves the safe region. Above 21 N those cycles leave the verified controller too
  little room: up to 23.5 N the pole stays well short of falling, but the cart runs into the end
  of the track.
- The demo's 16 N sits in the middle of that 10.75–21 N window, with about 5 N of margin on each
  side.

## Timing at rest and during a hang

I ran the system for 300 s at rest and then hung the active model 10 times
([evidence](evidence/2026-12-02_tst3_kvm_numbers.md)). The main image runs the QNX security
policy in open mode; the image without a security policy is shown for comparison.

| At rest (30,004 cycles) | With secpol: p50 / p99 / max | Without secpol: p50 / p99 / max |
| --- | --- | --- |
| supervisor → model round trip, inference included (deadline 3,000 µs) | 34 / 207 / 1,076 µs | 40 / 218 / 583 µs |
| time inside the model, from receive to reply | 15 / 51 / 236 µs | 16 / 57 / 280 µs |
| cycle wake-up latency, from the timer pulse to the supervisor running | 149 / 303 / 2,048 µs | 193 / 366 / 1,993 µs |
| deadline misses, period overruns, platform faults | 0, 0, 0 | 0, 0, 0 |
| black box cost per cycle (SHA-256 and copy), mean | 12.5 µs (0.13 % of the period) | 18.4 µs (0.18 %) |

| Hang of the active model, 10 times | With secpol | Without secpol |
| --- | --- | --- |
| detection and switch to the verified controller | **same cycle**, every time | same cycle |
| duration of the timed-out request (the kernel processes the expiry on the next clock tick) | 3,872–4,010 µs | 3,829–3,986 µs |
| hung model killed / restarted by the QNX High Availability Manager | +9 / +10–11 cycles | +9 / +10–11 cycles |
| back on the model, after 1 s of valid outputs | +120 cycles (about 1.2 s) | +120–121 cycles |
| platform faults during the fault phase | 15, all within about 0.6 s of a model restart | 0 |

The 15 late cycles with the security policy are the cost of its open mode. In that mode
`secpolgenerate` watches the kernel trace to learn the policy, and near a process start that
occasionally delays a cycle by up to about 11 ms. With `secpolgenerate` blinded, the same spawn
cycle produced 0 late cycles in 16 tries; with it watching, 9
([evidence](evidence/2026-12-02_secpol_open_jitter.md)). The supervisor counts these cycles as
platform faults, so the verified controller commands them and no model is blamed. The production
path is a secure-mode image with a complete compiled policy, which I did not build.

When the supervisor switches to the verified controller, it also measures how long the switch
took, up to the actuator's acknowledgment of the safe command. In the demo recorded on 2026-12-13
the switch took 112 µs from detection to the safe command being applied, 328 µs from the start of
the cycle, and 0 cycles ([status](evidence/2026-12-13_demo_kvm.status.txt)); in the one recorded on
2026-12-11 it took 117 µs and 240 µs ([status](evidence/2026-12-11_demo_kvm.status.txt)). The
dashboard shows these counters live. That run's other counters (2 late wake-ups, counted as
platform faults, and 14 plant cycles before the supervisor's first command) are explained in the
notes below.

<details>
<summary>Notes on the 2026-12-13 status file</summary>

The run counts 2 platform faults, two late wake-ups of which the worst was 7.3 ms (its one period
overrun, 17.3 ms). As with any platform fault, the verified controller commanded those cycles and no
model was blamed. Its plant counts 14 cycles without a fresh command, all of them before the
supervisor's first one: the plant counts every cycle before its first command as stale, and it ran
3,642 cycles for 3,628 commands.

</details>

## The priority-inheritance trap and the deadline fix

These experiments hang a model for 3 s, with or without a CPU-bound load at priority 40 on the
model's CPU, and count plant cycles that got no fresh command, which is to say control cycles lost
([evidence](evidence/2026-12-02_qnx3_priority_inheritance.md),
[after the fix](evidence/2026-12-02_sup2_ai_caller.md)). "Before" is the original design, where
the 10 ms loop sends to the model itself; "after" is the current one, where a caller thread sends
for it.

| Model's channel | Load at 40 | Cycles lost, before | Cycles lost, after | Hung model runs at |
| --- | --- | --- | --- | --- |
| `_NTO_CHF_FIXED_PRIORITY` | no | 0 | 0 | 20 |
| `_NTO_CHF_FIXED_PRIORITY` | yes | **402** (the deadline does not hold) | **0** | 20, starved |
| inherited (the QNX default) | no | **298** (the model spins at 55) | 0 | 54 |
| inherited (the QNX default) | yes | **298** | 0 | 54 |

In the full system, with the real model, nothing pinned and one load per virtual CPU, the
original design lost 218 cycles with 2 s loads, and the current one lost 0 in two runs with
longer, 3 s loads. Losing no cycle does not mean no stretch: in the 2026-12-11 regression the same
starved-hang test once stretched a period to 20.2 ms (2 overruns) without losing a command, so it
now runs last and does not stop the regression
([evidence](evidence/2026-12-11_regression_verif2.md)). The fixed-priority flag
is still needed after the fix: without it, a hung model spins at its caller thread's priority of
54 and takes a whole CPU away from everything below it.

I reduced the deadline problem to a small program with no Canary code,
`target/tools/tmo_minimal.c`, and ran each case three times
([evidence](evidence/2026-12-02_tmo_root_cause.md)):

| Case | `MsgSend()` with a 3 ms `TimerTimeout()` returns after |
| --- | --- |
| server idle, no load | 47–48 µs, success |
| request queued behind another one (SEND-blocked), loads on every CPU | 3.33–3.44 ms, `ETIMEDOUT` |
| the server already ran with the request, then the loads start | 3.13–4.07 ms, `ETIMEDOUT` |
| **the request wakes a fixed-priority server that the loads keep off the CPU** | **1,497 ms**, `ETIMEDOUT` only when the loads end |
| the same, without `_NTO_CHF_FIXED_PRIORITY` | 14.5–16.1 µs, success |

Fixed priority is how the loads got between the two threads here, not the cause. The condition is
a request that wakes a server thread that then cannot run. In the priority-inheritance experiment
above, the supervisor's 2 ms deadline on `ctrl_safe` did not fire either: its message had woken
`ctrl_safe`'s thread at an inherited 55, on a CPU the hung model held at 55.

## KVM against TCG

I ran the same image and code under QEMU's software emulation (TCG) on an Apple Silicon Mac and
under QEMU/KVM on a Linux x86 host ([evidence](evidence/2026-12-02_kvm_vs_tcg.md)):

| | QEMU TCG on an Apple Silicon Mac | QEMU/KVM on a Linux x86 host |
| --- | --- | --- |
| bare 10 ms timer: mean / max lateness | 1.80 / 5.5 ms | 0.17 / 0.53 ms |
| 5 minutes at rest: platform faults | 792 per minute | 0.2 per minute |
| full lifecycle test (`test_sup56`), 20 runs | 16 passed; each of the 4 failures was a good model wrongly blamed for a late reply ([evidence](evidence/2026-12-01_load_v3.md)) | **20 passed**, none wrongly blamed |
| recorded demo (`rec_demo`), 10 runs: v4 rolled back | 10 of 10 (one-step check 5, twin verdict 5) | 10 of 10 (twin verdict 10) |

TCG works, but it is not a real-time platform. It emulates x86 on ARM, and every now and then it
stalls the virtual CPU that runs a model while the supervisor's CPU keeps going. The supervisor
cannot tell that stall from a slow model, so it sometimes blames a good one: 16 of 20 test runs passed on TCG, and 5 of 6 in the
[reproduction from scratch](evidence/2026-12-02_repro_from_scratch.md), against 20 of 20 on KVM.
On KVM it is rare but not zero: the 2026-12-11 regression had 1 false rejection in 32 lifecycle
runs ([evidence](evidence/2026-12-11_regression_verif2.md)). The error is conservative. Its worst outcome
is a needless rollback or rejection, and the verified controller commands that cycle, so the
machine is never put at risk. KVM is the reference target.
