# Contributing to Canary

Canary is a runtime supervisor for QNX 8.0 that lets an untrusted AI controller be updated
safely. It runs on QNX in QEMU. These rules are how we work on it. Most of them exist because
breaking them once cost us a bug, a false result or a day.

Background reading:

- [README.md](README.md): what Canary does.
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): how it works and why.
- [docs/BUILD.md](docs/BUILD.md): how to build and run it.
- [docs/REQUIREMENTS.md](docs/REQUIREMENTS.md): the list of requirements.

## Working rules

1. **Work by requirement ID.** Each change belongs to a requirement in
   [docs/REQUIREMENTS.md](docs/REQUIREMENTS.md), such as `SUP-2`. Mark a requirement Done, with
   the short hash of the commit that met it, only after its acceptance criterion has been checked
   on the target. Work goes in priority order: P0, then P1, then P2.

2. **Never guess a QNX API.** Check every QNX-specific call against the official
   [QNX SDP 8.0 documentation](https://www.qnx.com/developers/docs/8.0/) before using it. Cite the
   page in a code comment the first time the call appears in a file. This covers `ChannelCreate`,
   `MsgSend`, `TimerTimeout`, `name_attach`, pulses, `resmgr_*`/`iofunc_*`, `ham_*`,
   `procmgr_ability`, `slog2*`, `posix_spawn` attributes and secpol. If the documentation leaves
   any doubt, write a small standalone test program first. Several of Canary's findings came from
   such tests.

3. **Prefer the QNX-native mechanism.** When there are two ways to build something, pick the one
   that uses message passing, pulses, a resource manager, HAM, security policies or the kernel
   trace. Add it to the "QNX features used" table in the README.

4. **Real-time hygiene in the 10 ms loop.** The supervisor's control loop does none of these:
   - call `malloc()`;
   - call `printf()` or anything else from stdio;
   - do blocking I/O;
   - run a loop with no bound.

   Every IPC call in the loop has a kernel deadline (`TimerTimeout()`), and logs go to slog2. The
   loop never sends a message to an untrusted process itself: a caller thread does. The model's
   channel is created with `_NTO_CHF_FIXED_PRIORITY`, so a hung model keeps its own low priority
   instead of inheriting the supervisor's. [ARCHITECTURE.md](docs/ARCHITECTURE.md#deadlines-against-an-untrusted-server)
   explains both.

5. **MISRA C:2012 in the safety core.** The safety core follows the mandatory and required rules
   of MISRA C:2012. Its files are listed in
   [docs/MISRA_DEVIATIONS.md](docs/MISRA_DEVIATIONS.md): the supervisor, `ctrl_safe`, the
   actuator, the plant, the model manager, the black box and the shared code. Run `make analyze`
   on every change to it. A new deviation goes into that file, with the rule, the location, the
   justification and the risk. `ctrl_ai` is untrusted on purpose and stays outside MISRA.

6. **One source for each parameter.** Physical and control parameters live in
   `common/params.json`, from which `common/params.h` is generated, and Python reads the same
   file. The cart-pole dynamics live only in `common/cartpole.c`, shared by `plant_sim` and the
   supervisor's digital twin.

7. **English everywhere.** Code, comments, identifiers, commit messages and documentation are
   in English.

8. **Build and test before claiming success.** `make target` must build with no warnings under
   `-Wall -Wextra`, and `make test` must pass. If a step cannot be run, say which one and give
   its command.

9. **Keep it reproducible.** Everything needed to build and run goes in the README, in
   `docs/BUILD.md` and in the Makefile. Never commit:
   - binaries or SDP files;
   - license keys;
   - the addresses of your own network. Those go in the git-ignored
     `common/params.local.json`.

10. **Small commits.** One requirement, or part of one, per commit, with its ID in the message,
    for example `SUP-2: add TimerTimeout deadlines to AI calls`.

11. **Batches: a smoke run first, then stop at the first failure.**
    - Before running a test N times, run each test of the batch once. If one fails, investigate
      before starting the batch.
    - On KVM, a batch stops at the first failure, which is analysed before going on. Never pile
      up identical failed runs.
    - On TCG (QEMU's software emulation), one isolated failure per batch is tolerated, because of
      its known jitter; the batch stops at the second.
    - The batch scripts enforce this (`batch_stop` in `scripts/qnx_env.sh`). `MAX_FAIL` defaults to
      1 on KVM and 2 on TCG, and `MAX_FAIL=0` turns the check off. They refuse to start unless
      `make verify-deploy` passes.

12. **Every change to target code is tested on the target before it is committed.** Run at least
    one `test_sup56` on KVM: `make deploy`, then `scripts/sup56_batch.sh <label> 1`. `make test`
    on the host does not exercise the target's paths. For example, QNX's `strtol()` sets `EINVAL`
    on empty input, and glibc's does not.

13. **Deploys are verified.**
    - `make deploy` first stops everything on the target and checks with `pidin` that no Canary
      process is left (`make stop`).
    - After copying, it checks the SHA-256 of every file it copied (`make verify-deploy`).
    - It fails loudly if either check fails. Never run tests against a target whose deploy
      failed.

14. **Talk to the target without a terminal.**
    - Use the Makefile's non-interactive targets: `check-target`, `deploy`, `start`, `stop`,
      `run BIN=.. T=..`, `status`, `logs`, `demo`.
    - Run `make check-target` before anything else.
    - Every ssh call uses `-o BatchMode=yes`, has a timeout and never uses `-t`.
    - Canary's processes never exit, so they run in the background. Read their state through
      `make status`, `make logs` and `/dev/canary/status`.

15. **Report numbers as comparisons.** KVM is still a virtual machine, and TCG emulates x86 with
    large jitter. Report relative comparisons and margins against deadlines, not absolute
    microsecond claims.

16. **Rebuilding the QNX image is a team decision.** Every result depends on the image, so agree
    on a rebuild first and keep a backup of the previous one.
