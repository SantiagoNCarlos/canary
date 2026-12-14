# Engineering quality

Canary's safety core is the supervisor, the verified controller (`ctrl_safe`), the actuator
path, the plant simulator, the model manager and the black box. This page describes how I
checked it: an independent code review, static analysis, a MISRA C subset, real-time coding
rules, tests and reproducible deploys. It ends with the review findings I deferred, and why.

## Contents

- [Code review with a clean context](#code-review-with-a-clean-context)
- [Static analysis](#static-analysis)
- [MISRA C:2012](#misra-c2012)
- [Real-time rules in the 10 ms loop](#real-time-rules-in-the-10-ms-loop)
- [Tests and reproducible deploys](#tests-and-reproducible-deploys)
- [Deferred review findings](#deferred-review-findings)

## Code review with a clean context

A separate reviewer, with no access to my reasoning or history, read the whole safety core
and treated the model process as an adversary: any unprivileged program could be on the other
end of its channel. It looked for concurrency bugs, error handling, numeric edge cases, ways the
10 ms loop could block, resource leaks and signal safety. It found 19 issues: 2 high, 6 medium
and 11 low, none critical. I fixed 11 of them, fixed 1 in part, and deferred the other 7 with a
reason for each ([review evidence](evidence/2026-12-02_code_review.md)).

The two high-severity issues are both fixed. In the first (R1), a hostile model could create its
channel with `_NTO_CHF_UNBLOCK`, ignore the kernel's unblock pulses and hold the supervisor's
evaluation thread indefinitely, because `TimerTimeout()` does not release a client from such a
server. A watchdog now kills that model within about a second;
[ARCHITECTURE.md](ARCHITECTURE.md#3-_nto_chf_unblock-and-the-watchdog) explains
the design. In the second (R2), a model deployed while another one was still on probation could
be promoted, leaving an unproven model as the hot standby. Promotion now waits until the active
model has finished its probation.

Every fix that could be shown on the target has a reproducer in `test_review.sh`, driven by a
deliberately hostile model (`target/tools/hostile_ai.c`). Each reproducer fails before its fix
and passes after it.

## Static analysis

`make analyze` (`scripts/static_analysis.sh`) runs three tools: qcc with extra warnings
(`-Wconversion -Wshadow -Wcast-qual -Wpointer-arith -Wstrict-prototypes`), the host's gcc 13
with `-fanalyzer` over the QNX headers, and cppcheck 2.13 with its MISRA C:2012 addon. The
analyzers found one real defect, a `memcpy()` from a null pointer, and triaging their reports
turned up a second, an unchecked `pthread_create()` for the hang-killer thread. Both are fixed.
The remaining reports were reviewed one by one and are documented as false positives in the
review evidence.

## MISRA C:2012

The safety core claims the mandatory and required rules of MISRA C:2012, and `make analyze`
checks it. Not every finding is fixed: 18 required rules keep findings, each with a documented
deviation. [MISRA_DEVIATIONS.md](MISRA_DEVIATIONS.md) records the rule set, what was fixed and
each remaining deviation with its justification and risk. The only mandatory rule the checker
reported, 17.3 (implicit function declarations), is enforced by the build itself with
`-Werror=implicit-function-declaration`.

## Real-time rules in the 10 ms loop

The supervisor's control loop never calls `malloc()`, never calls `printf()` and never does
blocking I/O. Every message it sends has a kernel deadline, and the one call that goes to an
untrusted process is made by a separate caller thread, so the loop's own deadline cannot depend
on that process. Logging goes through slog2, which does not block.

Every call in a tick has a deadline: 2 ms for the verified controller, 3 ms for the model and
2 ms for the actuator. The kernel handles a timeout on the next 1 ms clock interrupt, so each one
can stretch by up to a clock period, and the three together can come to about 10 ms from
wake-up. The design therefore does not guarantee that every tick ends within its 10 ms period:
that worst case needs the two trusted servers to stall in the same tick as a hung model. What it
does guarantee is that the model alone can cost a tick at most its deadline plus one clock period.
On KVM the longest tick measured 4.35 ms, during repeated hangs of the model.
[ARCHITECTURE.md](ARCHITECTURE.md#how-long-a-tick-can-take) gives the arithmetic, the
measurements and how a late tick is handled. The supervisor measures its own lateness every tick
and reports it in `/dev/canary/status`.

## Tests and reproducible deploys

`make test` runs the host unit tests for the cart-pole dynamics, the supervisor's rules, CRC,
SHA-256 and the model file format. On the target, 15 test scripts (`target/scripts/test_*.sh`, listed in
[BUILD.md](BUILD.md#tests)) and the full demo check, `canary_demo.sh`, exercise the running system.
Not every requirement has a test of its own: [REQUIREMENTS.md](REQUIREMENTS.md) links each one to its
evidence, a test, a recorded run or the code. `scripts/regression.sh` runs the whole target regression: one smoke
run of every test first, then the batches, and it stops at the first failure so that I
investigate instead of piling up failed runs. In the latest regression on KVM
([2026-12-11](evidence/2026-12-11_regression_verif2.md)) every single test passed, the full
lifecycle test passed 20 times out of 20, and the recorded demo passed 10 out of 10. It was the
fifth attempt:

- The first stopped on `test_tmo_starved`, which also fails now and then on the code before
  the round. That test now runs last and does not stop the regression; it passed.
- Two stopped on a test's own `pidin` lookup, which the tests now retry.
- One stopped on a model falsely blamed for a late reply, the known limit of a paused virtual CPU
  ([ARCHITECTURE.md](ARCHITECTURE.md#known-limits)).

`make deploy` first stops everything on the target and checks with `pidin` that nothing is left.
After copying, it checks the SHA-256 of every file it copied. The test batches refuse to start
against a target whose files do not match the local build.

## Deferred review findings

None of these changes who commands a cycle: the per-cycle checks and the switch to the verified
controller do not depend on them. The IDs refer to the
[review evidence](evidence/2026-12-02_code_review.md).

| Finding | Why it is deferred, and what mitigates it |
| --- | --- |
| A model can tell evaluation requests from real ones (the twin flag, uncounted twin timeouts, readable status memory), so it could game its shadow phase and the digital-twin verdict (R6) | It needs a protocol change. The per-cycle checks do not depend on it. |
| `name_open()` in the 10 ms loop, on reconnect, has no deadline (R7) | It runs only after a trusted server is lost, and it waits on the QNX path manager, not on the server. |
| A full task queue can drop a digital-twin verdict without a trace (R9) | It needs three excursions within about 12 cycles, which never happened in any run. Authority is not affected. |
| A platform-fault cycle also suppresses blame for an invalid or jumping output (R10) | It follows the written rule that nothing is blamed in such a cycle. An invalid output is still never applied. |
| Frequent triggers can postpone black box dumps (R16) | It needs a model crash-looping for a long time, and the ring in memory keeps the data. |
| The hang-kill request is sent once per streak of timeouts (R17) | Deferred; requests are now also resolved by model version, which narrows it. |
| The supervisor's own reconnection is counted as a timeout of the model (R18) | It only inflates counters; no output of the model is applied. |
| The size of a shared memory object is not checked when it is mapped (R19) | Partly fixed with `O_NOFOLLOW` and checked spawn attributes; the start order guarantees the size. |

Two more came from the final clean-context review of the code (December 11), both about the
loop's calls on its own channels in `ai_call()` (`target/supervisor/ai_call.c`), and both are
fixed, with the full regression run again afterwards:

- An error of the loop's own pulse calls (`MsgSendPulse()`, or `MsgReceivePulse()` other than
  the deadline) was counted as a V1 fault of the model.
- The return value of `TimerTimeout()` before the loop's `MsgReceivePulse()` was not checked; had
  it failed, that receive would have waited without a deadline. It is now checked, and the loop
  gives up at once.

Either case now marks the cycle as a platform fault (`own_fault`): `ctrl_safe` commands it, the
model is not blamed, and its run of timeouts is left as it was. The rule is tested in
`tests/host/test_rules.c`.
