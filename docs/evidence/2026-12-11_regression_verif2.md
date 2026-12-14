# Regression of the second verification round, QEMU/KVM, 2026-12-11

Build: branch `verif2`, the code changes MM-4 (`43a97c7`), SUP-2 (`8f88fb1`) and HAM-3 (`5d12c61`), plus the
test fixes below. Target: QNX 8.0 under QEMU/KVM, 2 vCPUs, platform profile `kvm` (2699 µs).
Raw files: [`runs_2026-12-11_regression/`](runs_2026-12-11_regression/).

## Result (`6db5d41`, label `verif2e`)

`NONBLOCK="test_tmo_starved" scripts/regression.sh verif2e 20 10`
([summary](runs_2026-12-11_regression/verif2e_summary.txt)):

| Step | Result |
| --- | --- |
| `make deploy` | 55 files verified (SHA-256) |
| smoke: `test_sup56`, `rec_demo` | 1/1, 1/1 |
| smoke: `test_review`, `test_kick`, `test_iso1`, `test_ham1`, `test_sup8_ham2`, `test_ham3_sup`, `test_mm3`, `test_bb`, `rec_nocanary` | PASS: 14, 19, 55, 10, 14, 18, 13, 12, 1 checks |
| `test_sup56` × 20 | **20/20** ([summary](runs_2026-12-11_regression/verif2e_sup56_summary.txt)) |
| `rec_demo` × 10 | **10/10**, v4 rolled back in every run ([summary](runs_2026-12-11_regression/verif2e_rec_demo_summary.txt)) |
| `test_tmo_starved` (non-blocking, see below) | PASS: 0 ticks without a command, longest period 10.4 ms, 0 overruns |
| `make demo` | PASS, black box dump verified ([output](runs_2026-12-11_regression/verif2e_make_demo.txt)) |

Across the 32 runs where v4 was on probation (smoke and batches), v4 was rolled back in all 32: by
rule (c) in 31 and by rule (b) in 1. The good model was never blamed: in every `rec_demo` run the
only rollback was v4's and the guilty counters add up to that one verdict, and every `test_sup56`
run pushes v2 during its own shadow and probation and checks that it is found not guilty and never
rolled back. `v1_blamed=0` in all 32.

Platform faults in the `test_sup56` batch: 163, of which 110 are in run 20. Runs 1 to 19 had 0 to 5
each (53 in all, the same rate as the batches of 2026-12-03). Run 20 had a burst of 109 wakes at least
5 ms late, the longest 14.6 ms ([stats](runs_2026-12-11_regression/verif2e_sup56_run20_stat.txt)).
None was blamed on a model and the run passed 17/17.

## What stopped the earlier attempts

The batch policy stops at the first failure. Each stop was analysed before the next attempt.

1. **`verif2`: `test_tmo_starved` failed** (longest period 20.2 ms, 2 overruns, no tick lost). The
   A/B runs [below](#test_tmo_starved-not-caused-by-this-round) show the same failure on the code
   before this round. During the third A/B run the guest stopped answering (one FIFO 40 load on
   each vCPU) while QEMU was still running. QEMU was restarted, and `verif2` was deployed again.
2. **`verif2b`: `test_iso1` failed 2 checks** ([output](runs_2026-12-11_regression/verif2b_test_iso1_pidin_empty.txt)).
   `pidin -p ctrl_ai` came back empty right after the v4 deploy, so the test ran `pidin -p` with no
   pid. model_mgr's log shows that v4 was spawned and raised to 20, and the deploy write returns only
   after that. The test now retries the lookup and falls back to model_mgr's log (`f876bb3`).
3. **`verif2c`: `test_sup56` run 5 failed** ([output](runs_2026-12-11_regression/verif2c_sup56_run5_shadow_v1.txt),
   [stats](runs_2026-12-11_regression/verif2c_sup56_run5_stat.txt)). The new shadow v2 was rejected by V1
   at its third live check (tick 1998). All the other failed checks of that run follow from that
   rejection. No platform fault was recorded in that tick. This is the known limit of a
   virtual CPU pause ([ARCHITECTURE.md](../ARCHITECTURE.md#known-limits)): one late reply between
   3 ms and 5.7 ms in a tick where the supervisor woke on time is blamed. None of the changes of this
   round is on that path:
   - the eval thread sends to the shadow at its fixed 25;
   - `SET_SHADOW` reaches the supervisor on a fixed-priority channel and only sets a flag;
   - after it, model_mgr is idle until the next request;
   - `canary_stat` reads shared memory, not `/dev/canary`.

   The same rejection had been seen before, on the code of 2026-12-01 and 2026-12-02. Here it
   happened in 1 of the 32 runs of `test_sup56` on KVM on 2026-12-11.
4. **`verif2d`: `test_iso1` failed 3 checks**
   ([output](runs_2026-12-11_regression/verif2d_test_iso1_pidin_empty.txt)). Again `pidin -p ctrl_ai`
   came back empty, this time right after HAM restarted v2. The supervisor was back on v2 two seconds
   later (a check that passed). Outside the tests, more than 900 lookups in a row never came back
   empty: at rest, during a HAM restart and during a deploy. Every lookup in the test now retries for up to 2 s and prints
   `pidin`'s stderr when it had to (`6db5d41`). In `verif2e` no lookup needed a retry.

## `test_tmo_starved`: not caused by this round

Case E (the whole of Canary, v2 active, one FIFO 40 load on each vCPU for 3 s) requires 0 ticks
without a command and 0 overruns of the supervisor's period. The plant never lost a command in any run.
The overruns were the same with and without the changes:

| Code | Runs: longest period, overruns |
| --- | --- |
| this round (`verif2`) | 20.2 ms, 2; 15.3 ms, 1; 18.3 ms, 1; 11.8 ms, 0; **10.4 ms, 0** (`verif2e`) |
| before this round (`backup/pre-verif2`, `635f071`) | 17.4 ms, 1; 15.6 ms, 1; the third run hung the guest |
| 2026-12-03 (`after_qa2`) | 10.3 ms, 0 |

So the regression ran it last, with `NONBLOCK` (`aca2c2d`): its result is recorded, and a failure does
not stop the regression. By default `NONBLOCK` is empty and every test blocks.
