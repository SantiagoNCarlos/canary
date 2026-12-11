# Code quality block: code review and static analysis (2026-12-02/03)

**Question:** does the safety core have defects that a fresh reviewer or the static analyzers can
find, and are the serious ones fixed without changing the behaviour shown so far?

**Answer.**
- The review found 19 issues: 2 high, 6 medium and 11 low. None was critical.
- 11 were confirmed and fixed (R1–R5, R8, R11–R15) and 1 partly (R19), among them both highs:
  - **R1:** an untrusted AI could block the supervisor's evaluation thread and model_mgr for ever;
  - **R2:** a model could be promoted while the active one was still on probation.
- One sub-claim of R1 was shown false on the target, and the rest are deferred, with reasons.
- Static analysis found one more real defect, a `memcpy` from NULL. Triage found one more, an
  unchecked `pthread_create` of the hang killer. Both are fixed.
- MISRA C:2012 is covered in `docs/MISRA_DEVIATIONS.md`.

## Method

1. **Review with a clean context.** A separate reviewer with no prior context read the safety core:
   - the supervisor, including the AI caller threads (SUP-2) and the eval thread;
   - `common/rules.c`, ctrl_safe, actuator_drv, plant_sim, model_mgr;
   - the black-box writer and `target/lib`.

   It looked for concurrency issues, error handling, numeric edge cases, ways the 10 ms loop could
   block, resource leaks and signal safety, and gaps against the design (the checks and the model states in
   [ARCHITECTURE.md](../ARCHITECTURE.md)). It treated
   ctrl_ai as an adversary (any unprivileged process). It changed nothing. Its full report is in
   `runs_2026-12-02_qa/reviewer_report.md`.
2. **Static analysis:** `make analyze` (`scripts/static_analysis.sh`). It runs:
   - qcc with `-Wall -Wextra -Wconversion -Wshadow -Wcast-qual -Wpointer-arith
     -Wstrict-prototypes`;
   - gcc 13 `-fanalyzer` against the QNX headers;
   - cppcheck 2.13 with the MISRA C:2012 addon.
3. **Triage.**
   - Each finding was checked against the code.
   - Where possible, it was reproduced on the KVM target **before** the fix with a test that
     fails (`target/scripts/test_review.sh`, `target/tools/hostile_ai.c`), and that test was run
     again after the fix.
   - The full regression was run afterwards (section "Regression").

## Review findings and triage

Severity is the reviewer's; no finding was rated critical. "Repro" means a target test that failed
before the fix and passes after it.

| ID | Sev. | Finding | Decision | Fix / reason |
| --- | --- | --- | --- | --- |
| R1 | high | An AI server whose channel has `_NTO_CHF_UNBLOCK` (any unprivileged process may set it) and that ignores unblock pulses keeps a REPLY-blocked client for ever: TimerTimeout does not release it. That client is the eval thread's live, twin and verdict requests, or model_mgr's warm-up. | **Confirmed, fixed** (`5106bba`, `1d35950`). Repro R1a, R1b. | **Supervisor:** the eval thread publishes which AI it is waiting on and since when. Once that wait passes 1 s, the 10 ms loop posts a kill request through the existing hang-kill path, and model_mgr kills the instance (by pid, or by version). **model_mgr:** a watchdog over its own warm-up sends (1 s), checked by the hang-killer thread. |
| R1′ | (part of R1) | `name_open()` to a server that never answers `_IO_CONNECT` blocks the opener. | **Discarded: false positive, tested.** | `hostile_ai -c` holds every connect. `name_open()` of a local name still returned at once on QNX 8.0. Why the kernel does not wait for the server there was not investigated; the observed behaviour is what counts for R1. |
| R2 | high | A model deployed while the active one is on probation gets promoted. The unproven active model becomes STABLE standby, and the last proven model is reaped. | **Confirmed, fixed** (`5106bba`). Repro R2. | The shadow criterion waits while the active model is in PROBATION. A new model is promoted only once the current one is STABLE, and then the proven model is its standby. |
| R3 | medium | A failed seqlock read of the plant state leaves a torn state, and the loop then uses it. | **Confirmed, fixed** (`5106bba`). | The state is read into a temporary and copied only on success. Otherwise the previous state stays (counted as `stale_state`). |
| R4 | medium | A shadow can be promoted while its own rule-(c) verdict is still queued. | **Confirmed, fixed** (`5106bba`). | No promotion while a `TASK_VERDICT` for the shadow is queued, or while the state is outside E. |
| R5 | medium | Probation can expire while a rule-(c) verdict on the active model is pending. | **Confirmed, fixed** (`5106bba`). | `guilty_c_tick` is published before the slot. A verdict for an excursion that started inside probation rolls back even if it arrives after the probation timer ran out. |
| R6 | medium | The AI can tell evaluation from command: the TWIN flag in requests, uncounted twin timeouts, and 0644 status shm. So it could game shadow, twin and (c). | **Deferred:** protocol and design decision for the team. | Per-tick authority (V1–V4, outside E) is not affected. Hiding TWIN, counting twin timeouts and the shm mode change the lifecycle protocol; they are listed for the next iteration. |
| R7 | medium | `name_open()` in the 10 ms loop on reconnect has no deadline. | **Deferred.** | It runs only after a trusted server (ctrl_safe, actuator) is lost. Per R1′, `name_open` does not wait on the server, only on the path manager (procnto). Moving the reconnect off the loop is a larger change. |
| R8 | medium | A model file is not pinned between validation and every (re)load (HAM restart, reuse by name). | **Confirmed, fixed** (`1d35950`). Repro R8. | `deploy` accepts only files directly under the real path of `<dir>/models`, owned by root and not writable by group or others. An unprivileged process can then no longer swap the file after validation. |
| R9 | low | A full task queue (4) or the single job mailbox can drop rule-(c) jobs or verdicts with no trace. | **Deferred.** | It needs three excursions within about 12 ticks. That was never seen in any run, and the fix (drop counters, priority for the active model's verdict) is a design change. |
| R10 | low | A platform-fault tick suppresses V2–V4 blame as well as V1. | **Deferred:** a question of design intent, the team decides. | The design says such a tick is blamed on no one. Authority is not affected (out-of-range or NaN output is never applied). |
| R11 | low | A failed deploy leaks the spawned ctrl_ai and its HAM entity. | **Confirmed, fixed** (`1d35950`). | `abandon_instance()` (HAM detach + SIGKILL) on warm-up, raise or SET_SHADOW failure. |
| R12 | low | The supervisor's own command channel is not fixed-priority. | **Confirmed, fixed** (`5106bba`). | `_NTO_CHF_FIXED_PRIORITY`. |
| R13 | low | The main→eval wake-up can be lost if `MsgSendPulse` fails. | **Confirmed, fixed** (`5106bba`). | `eval_waiting` is restored on failure, so the next tick retries. |
| R14 | low | NaN gaps: a non-finite `u` from ctrl_safe went through the clamp; plant_sim's CRASHED test is false for NaN; the kick force was unbounded. | **Confirmed, fixed** (`5106bba`, `73b30f3`). | A non-finite `u_safe` is an error, and the local LQR is used. A non-finite state is CRASHED. The kick is clamped to ±`CANARY_KICK_F_MAX`. |
| R15 | low | Servers do not check the received message length. | **Confirmed, fixed** (`5106bba`, `1d35950`, `73b30f3`). | `ipc_refuse_short()` (EBADMSG) in the supervisor, plant_sim, actuator_drv and ctrl_safe. In model_mgr's `io_write`: an underflow-free bound and a full `resmgr_msgget`. |
| R16 | low | Black-box dumps can be postponed for ever by triggers less than 500 records apart, and `head < seen` stops scanning. | **Deferred.** | Needs a crash-looping AI under HAM for a long time. The ring itself keeps the data, and the fix changes the dump policy (BB requirements). |
| R17 | low | The hang-kill request is sent only once per streak. | **Deferred, partly mitigated.** | Requests with an unknown pid are now resolved by version in model_mgr (R1 fix). Repeating the request is left for later. |
| R18 | low | ENOTCONN (the supervisor's own connection state) is blamed on the model as V1. | **Deferred:** blame semantics, the team decides. | It only inflates counters during reconnect windows. It never applies an AI output. |
| R19 | low | The child's log is opened without `O_NOFOLLOW`; `posix_spawnattr_*` returns are unchecked; `ipc_shm_open_ro` does not check the size. | **Partly fixed** (`1d35950`). | `O_NOFOLLOW`, and every `posix_spawnattr_*` return is checked (fail closed). The shm size check is deferred: it was never seen, and the start order is plant_sim before the supervisor. |

## Static-analysis findings (non-MISRA)

| Tool | Finding | Decision |
| --- | --- | --- |
| gcc -fanalyzer, cppcheck `nullPointerRedundantCheck` | `sup.h` `ver_copy`: `memcpy` from a possibly NULL `src` (undefined even for n = 0) | **Confirmed, fixed** (`5106bba`): `if (src)`. |
| gcc -fanalyzer | `eval.c` `task_pop`: buffer over-read | **False positive.** `g_qn` is bounded by the `TASKQ` check in `task_push`. The analyzer does not follow that invariant across calls. |
| gcc -fanalyzer | `sup.h:150` "use of uninitialized value `src`", reached from `shadow_take_request` | **False positive.** `ver` is filled by `memcpy` from shared memory and NUL-terminated before the call. The analyzer treats the shm contents as uninitialized. |
| gcc -Wcast-qual (32) | Atomic loads through `const` pointers to read-only shm; `argv` for `posix_spawn` | **Deviation D-11.8** (`docs/MISRA_DEVIATIONS.md`). |
| gcc -Wconversion / -Wsign-conversion (21) | `uint64`→`double` in the status text; `int`→`short` in `SIGEV_PULSE_INIT`; `TIMER_ABSTIME \| TIMER_PRECISE` as `int`; resource-manager byte counts | **Fixed:** explicit casts. The values are bounded, so the code does the same thing. |
| cppcheck `shadowFunction`, `constVariablePointer`, `constParameterPointer`, `knownConditionTrueFalse` | Style | **Not changed:** style only, in tested code. |
| Triage (hand check around the MISRA 17.7 hits) | `model_mgr` creates the hang-killer thread without checking `pthread_create` (the R1 kill path), and does not check that thread's `rt_set_fifo` | **Fixed:** model_mgr fails closed at start-up if the thread cannot start, and logs a SCHED_FIFO failure. |

## Reproducers

`target/scripts/test_review.sh` (on the target: `sh /data/canary/scripts/test_review.sh`):

| Part | Before the fix | After the fix |
| --- | --- | --- |
| R2 | **FAIL**: v4 PROMOTE at 13.1 s, v5 PROMOTE at 26.0 s, while v4 was still on probation (20 s) | PASS: v5 is promoted only after v4 is STABLE, and v4 is its standby |
| R1a | **FAIL**: the eval thread was held until hostile_ai exited at 60 s ("answered 5, held 1, ignored 1 unblock pulses"), and v3 was never evaluated | PASS: "evil holds the eval thread for 1008 ms: kill request #1", SIGKILL from model_mgr 12 ms later, evil REJECTED, then v3 evaluated as usual, v2 kept command, the plant never crashed |
| R1b | **FAIL**: `/dev/canary/status` stopped answering | PASS |
| R8 | **FAIL**: `/tmp/r8.cnry` was accepted | PASS: refused (EACCES) |

Raw output: `runs_2026-12-02_qa/review_reproducers_before_fix.txt` and
`review_reproducers_after_fix.txt`.

## Incident: a MISRA fix broke the kick (found by the regression)

The first regression run after the MISRA fixes failed test_sup56 in 11 of 11 runs, with the same
9/17 each time. v4 in shadow got the 22 N kick, no rule-(c) verdict came, and v4 was promoted.

**Cause:** the 22.8 change in `do_kick` (`5d83b30`) tested `errno` after `strtol()` on the text
after the force. Every script writes the kick without a duration (`echo 16 > /dev/canary/kick`), so
that text is empty. QNX's `strtol()` sets `EINVAL` when there is nothing to convert; this was
checked on the target with a small program, and POSIX allows it. Every kick was therefore refused
and never reached the plant (`u_kick=+0.00`).

`make test` did not see it. The parsing runs only on the target, and glibc's `strtol()` does not set
`EINVAL` there.

**Fix:** `759a0e0`, the duration is converted only when it is present.

**Regression test:** `target/scripts/test_kick.sh` (`17c26ea`).
- With model_mgr built from `5d83b30` it fails on the kick without a duration: the write is
  refused and the plant gets nothing.
- With the fix it passes 19/19.
- Raw output: `runs_2026-12-02_qa/test_kick_5d83b30.txt`, `test_kick_fixed.txt`.
- There is no host version: glibc's `strtol()` does not set `EINVAL` on empty input, so the bug does
  not exist off the target.

**Process changes** (CONTRIBUTING.md rules 11–13, `3a08d9b`, `6810848`):
- every fix to target code gets a `test_sup56` on KVM before its commit;
- batches start with a smoke run and stop at the first failure on KVM;
- `make deploy` stops and checks the target before copying, and verifies every file's SHA-256 after
  copying. The first redeploy after the incident had failed without anyone noticing, and the old
  model_mgr kept running.

## Semantic review of every MISRA change

After the incident, the whole diff of the MISRA fixes (`968b447..759a0e0`, C sources) was read again
for changes of behaviour. The commit `968b447` (suffixes) is not listed: its 24 stripped binaries
are byte-identical.

| File | Change | Verdict |
| --- | --- | --- |
| Makefile | `-Werror=implicit-function-declaration` | No change of behaviour (build only). |
| `common/sha256.c` | `rotr(…, unsigned n)`, `32U - n`; `bits >> (unsigned)(56 - 8 * i)` | No change of behaviour: the counts are constants 2..25 and 0..56 (SHA-256 vectors in `make test`). |
| `target/lib/rt.c` | `(short)` pulse priority and code in `SIGEV_PULSE_INIT` | No change of behaviour: the fields are `short`, so the conversion happened anyway, and the values (priorities ≤ 63, pulse codes < 128) fit. |
| `target/lib/rt.c` | `(int)(TIMER_ABSTIME \| TIMER_PRECISE)` | No change of behaviour: same implicit conversion made explicit (gcc: modulo 2^32). |
| `target/lib/status.c` | `(double)` on `uint64` before `/ 1e3`; `break` after `default` | No change of behaviour. |
| `target/lib/status.c` | `1U << (unsigned)i` | No change of behaviour (i in 0..4). |
| `target/model_mgr` `io_read`, `io_write` | `(long)nbytes`, `(off_t)nbytes`; `break` after `default` | No change of behaviour: bounded by the buffer and message sizes. |
| `target/model_mgr` `warm_up` | `++tries` out of the initializer | No change of behaviour: same value, same order. |
| `target/model_mgr` `do_kick` | `errno` tested after `strtod`; the duration is parsed only when present, with `errno` and an end check | **Changes behaviour:** the `5d83b30` version refused every kick without a duration (the bug above), and `759a0e0` fixed it. Two edge cases stay deliberately stricter than before: (1) an invalid duration (`"16 abc"`) is refused, where it used to fall back to 100 ms; (2) a force that underflows (`"1e-400"`) is refused, where it used to be a 0 N kick. No script writes either (`test_kick.sh` checks the first). |
| `target/model_mgr` `find_pids` | `errno = 0`, skip on `errno` | No change of behaviour: a non-numeric `/proc` entry was skipped before by the `*end` test. A numeric overflow is skipped now, where before the `open` of a missing `/proc/<LONG_MAX>` failed. |
| `target/model_mgr` reaper; `eval.c`; `main.c` V1 follow-up; blackbox dump | Empty final `else` with a comment | No change of behaviour. |
| `target/model_mgr` hang killer | `rt_set_fifo` result logged | No change of behaviour (a log line on failure). |
| `target/model_mgr` `main` | `pthread_create` of the hang killer checked: exit 1 on failure | **Changes behaviour, only when the thread cannot be created:** model_mgr refuses to start instead of running without the R1 kill path. Fail closed, intended. |
| `target/plant_sim` options | `strtod`/`strtol` with `errno` instead of `atof`/`atoi` | **Changes behaviour, only for invalid input:** `-x abc` is a usage error now, where it used to give 0. The only caller passes numbers (`PLANT_ARGS="-t 0.3"` in tests). |
| `target/supervisor/main.c` rollback log | `"abc"[rule - 1]` for rule 1..3, else `'m'` | No change of behaviour: `rollback()` gets only `RULE_NONE`..`RULE_C` (0..3). |
| `target/supervisor/main.c` `-c` runmask | `errno = 0`; runmask 0 on error | No change of behaviour that matters. An invalid mask gave 0 before as well. An overflow now gives 0 ("do not set a runmask") instead of all ones; both mean every CPU. |
| `target/supervisor/eval.c`, `main.c` | `1U << (unsigned)b` | No change of behaviour (b, i in 0..4). |

So only `do_kick` needed a correction, and it is fixed. The other changes of behaviour are on
invalid input or a failed start-up, and they are the intended stricter handling.

## Regression (KVM, `scripts/regression.sh`, code at `6810848`)

The deploy was verified by SHA-256 (54 files). The smoke runs came first, then the batches with
fail-fast. Raw data: `runs_2026-12-02_qa/regression/`.

| Test | Result |
| --- | --- |
| `make test` (host) | OK, 25 tests |
| Smoke: test_sup56 ×1, rec_demo ×1 | PASS, PASS |
| test_review (R1a, R1b, R2, R8) | PASS, 14 checks |
| test_kick | PASS, 19 checks |
| test_iso1 | PASS, 54 checks |
| test_ham1 | PASS, 10 checks |
| test_sup8_ham2 | PASS, 14 checks |
| test_bb | PASS, 12 checks |
| test_tmo_starved | PASS |
| Demo without Canary (rec_nocanary) | PASS: the pole falls after the kick |
| test_sup56 ×20 | **20/20 PASS**. 0 V1 blamed, 0 AI timeouts, 54 platform faults. v4 caught by (c) 17, (b) 3. Baseline before the block: 20/20, (c) 19, (b) 1. |
| rec_demo ×10 | **10/10 PASS**. v4 rolled back by (c) 10/10 (ticks 2860–2867), 9/9 events every run, 0 V1 blamed. Baseline: (c) 10/10. |

**On (b) and (c).** On probation, v4 may be caught by rule (b) (a V4 output in the same tick) or by
rule (c) (excursion plus twin verdict, about 4 ticks later). Which one acts depends on the phase of
the kick. The acceptance criterion of SUP-6 ([REQUIREMENTS.md](../REQUIREMENTS.md)) accepts either one, because both catch v4 and the plant never falls.

A first rec_demo batch was judged with "(c) only", and fail-fast stopped it at run 2, which was a
(b) at tick 2859. The batch criterion is now "(b) or (c)", and the rule that acted is reported for
information. The same split was seen before this block: 1 of 20 in the test_sup56 baseline, and
the HOST-1 demo recorded on the old code.
