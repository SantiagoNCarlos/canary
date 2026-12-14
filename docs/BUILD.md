# Building and running Canary

This guide takes you from a clean clone to the running demo on QNX 8.0 under QEMU/KVM, and then
covers the dashboard, driving the system by hand, the macOS alternative and the tests. The QNX
image itself is described in [image/README.md](../image/README.md).

## Contents

- [What you need](#what-you-need)
- [From scratch on a Linux host with KVM](#from-scratch-on-a-linux-host-with-kvm)
- [The dashboard](#the-dashboard)
- [Driving it by hand](#driving-it-by-hand)
- [See each QNX feature at work](#see-each-qnx-feature-at-work)
- [Alternative: macOS with QEMU TCG](#alternative-macos-with-qemu-tcg)
- [Tests](#tests)
- [Repository layout](#repository-layout)

## What you need

| What | Version and notes |
| --- | --- |
| QNX SDP | 8.0 with a license (`source ~/qnx800/qnxsdp-env.sh`), plus the HAM package `com.qnx.qnx800.target.os_services.ham` from the QNX Software Center |
| Toolchain | `qcc -Vgcc_ntox86_64` (gcc 12.2), C11 |
| Host | Linux x86_64 with `/dev/kvm`, `qemu-system-x86_64`, `tmux` and Python 3.10 or later |
| ssh | a key pair (`ssh-keygen -t ed25519` if you have none) |
| Target | QNX 8.0 x86_64 under QEMU/KVM, built by `make image` |

## From scratch on a Linux host with KVM

I followed these steps from a clean clone on 2026-12-02. In that run QEMU ran on a second Linux
machine; the single-host layout below differs only in the `SRC` path
([reproducibility evidence](evidence/2026-12-02_repro_from_scratch.md)).

First build everything on the host, then build the QNX image and boot it:

```sh
git clone <this repository> canary && cd canary
source ~/qnx800/qnxsdp-env.sh

make target                  # every QNX binary into build/x86_64/, -Wall -Wextra, no warnings
make models                  # demo models v2, v3 and v4 (creates the Python venv; about 1 min)
make test                    # host unit tests, including the ones that load the models

make image                   # into ~/canary-image (IMAGE_DIR=...), with your ~/.ssh/id_ed25519.pub
SRC=~/canary-image/output tmux new -d -s qemu-kvm scripts/kvm/boot-kvm.sh
```

Add the target's ssh alias to `~/.ssh/config`. Every image build generates a new host key, so
the alias must not pin it:

```
Host qnx-kvm
  HostName 127.0.0.1
  Port 2222
  User root
  StrictHostKeyChecking no
  UserKnownHostsFile /dev/null
  LogLevel ERROR
```

Then deploy, install the security policy and restart QEMU so that the policy is loaded. The
last step runs the demo sequence three times, with a check at every step:

```sh
make check-target            # prints "target ok (qnx-kvm)"
AUTOSTART=1 make deploy      # stop and check with pidin, copy, check SHA-256; Canary starts at every boot
make secpol                  # compile image/secpol/canary.pol into /data/var/secpol
tmux kill-session -t qemu-kvm
SRC=~/canary-image/output tmux new -d -s qemu-kvm scripts/kvm/boot-kvm.sh

make demo N=3                # prints DEMO: PASS three times; the black box is verified on the host
```

The other `make` targets are `start`, `stop`, `status`, `logs`, `run BIN=.. T=..`,
`verify-deploy`, `bbfetch` (copy the black box dumps and verify them), `analyze` and
`kick-sweep`. Every target command is non-interactive (`ssh -o BatchMode=yes`, no tty) and
bounded by a timeout.

## The dashboard

```sh
python3 host/dashboard/dashboard.py        # live: listens for the target's telemetry on UDP port 5555
python3 host/dashboard/dashboard.py --replay docs/evidence/2026-12-13_demo_kvm.log   # a recorded run, no target needed
```

Then open http://localhost:8080. The dashboard uses only the Python standard library.

### What it shows

- **Three characters, one color each:** the Current AI (the model last seen stable), the New AI
  (the one under test or on probation) and the Backup controller (`ctrl_safe`, no AI). Who is
  named which comes from the model's role, not from its version; the version is shown small next
  to the name.
- **Who's driving:** the box at the top. While the Backup controller drives, it shows the last
  switch time next to it, with its share of one control cycle (the period in `params.json`).
- **The machine:** the cart-pole, with the pole in the color of the driver, the driver's force as
  an arrow and a push as a bigger arrow with its force on it.
- **How close to losing the pendulum:** a bar beside the cart, V / c_max, red past the edge of the
  safe region.
- **A card for the moment**, beside the cart (see [below](#the-card-beside-the-cart)).
- **The last 10 s:** who drove, as a colored band; the controller's force; the push as a spike of
  its own; and a numbered mark where each step's line first showed, so the band, the mark and the
  line change in the same frame.
- **The story:** a strip fixed at the bottom tells it in six numbered steps (the README's table
  says what each one means).
- **Details**, closed by default: counters, switch timings, the AI's reply times, blame by rule,
  platform faults, the distance to the edge of the safe region and the event list.
- **The header** names the project and the platform ("Real QNX processes on QNX 8.0";
  `--target-label "QNX 8.0 in a virtual machine (QEMU/KVM)"` adds where). In replay it says at what
  speed the recording plays (`--speed`, 1× is real time).

### The player

The page shows every state 0.6 s after it arrives, so it knows a push before it lands and draws it
coming. The bottom strip also has the player:

- **Real time** shows the states at the speed of the run.
- **Step by step** stops the view at each step of the story (a shadow deployment, a rejection or
  promotion, a push about to land, a switch, a rollback, a recovery) until you press Play (or the
  space bar).

The run itself never waits. The page keeps receiving, Play goes on from the paused state at the
speed of the run, the strip says how far behind live (or the replay) the view is, and Go live
catches up. Every time and counter on screen is the one measured on the target for the state being
shown, so neither the delay nor a pause changes them. The choice is remembered in the browser.

### The card beside the cart

While a New AI is tested, the card shows its runs on the digital twin, one square for each finished
run, and PASS or FAIL when it is promoted or rejected.

When a model is rolled back by rule (c), the card plays the model's run in the digital twin that
decided it, from the state where the pendulum crossed the edge, as a small violet cart-pole in step
with the real run. The twin runs 1 s, as the supervisor's check does, and the card says where its
pole is when it stops. The card needs the twin's trajectories, which the telemetry does not carry:

```sh
host/dashboard/twin_trace.py DUMP --models build/models --out LOG.twin.json
```

takes the exact state from a black box dump (`/data/canary/blackbox/*_ROLLBACK_*.bin` on the
target), reruns the supervisor's twin code on it (`build/host/test_rules --twin`, from `make test`),
checks the result against the supervisor's verdict, and writes the traces next to the recording,
where `--replay` finds them (`--twin` names another file). Without a trace file the card is not
drawn.

### Recorded runs

Four recordings are in the repository, and each plays back with `--replay`:

| Recording | What it is |
| --- | --- |
| `docs/evidence/2026-12-13_demo_kvm.log` | the demo with Canary, recorded with the current code: rule (c) catches v4. The GIFs in `docs/media/` come from it, and its twin trace is `2026-12-13_demo_kvm.twin.json` |
| `docs/evidence/2026-12-11_demo_kvm.log` | the same demo two days earlier, without a twin trace |
| `docs/evidence/2026-12-02_host1_demo_kvm.log` | an earlier demo run, in which rule (b) caught v4 |
| `docs/evidence/2026-12-02_nocanary_demo.log` | the same model and push without Canary |

### Rendering the GIFs

`host/dashboard/make_gif.py` renders the GIFs in `docs/media/` from a recorded log at the speed of
the run: `dashboard_demo.gif`, the README's, and `dashboard_rescue.gif`, a shorter loop that starts
at the promotion. It needs Playwright and Pillow; the dashboard does not.

- It holds each new step of the story, at its exact tick, for as long as it takes to read (at
  least 2 s), on a frame marked "paused to read".
- Skipped stretches are noted in the same strip, one note at a time.
- `--slow FROM:TO:FACTOR` plays a stretch slower, marked "slow motion"; the frames after it, up to
  the next hold, are marked "normal speed".
- It hands the page the recording's pushes first, so they are drawn coming, as on the live page.
  The push is held when it lands, not while it is coming.
- The last frame carries a closing card with the run's switch time.

### The dashboard on another machine

On a single host nothing needs configuring, because the target's default telemetry destination,
`10.0.2.2`, is the machine running QEMU. If the dashboard runs on another machine, put its
address in `common/params.local.json`, which git ignores, and run `make deploy` again:

```json
{ "telemetry": { "targets": { "kvm": { "host": "<dashboard address>", "port": 5555 } } } }
```

If the dashboard's machine cannot receive UDP from the target at all, you can carry the telemetry
over ssh instead. A second telemetry instance sends to the target's loopback, `canary_udprx`
writes the datagrams to a file, and ssh streams that file to a dashboard that reads its standard
input:

```sh
ssh -o BatchMode=yes qnx-kvm '/data/canary/bin/canary_udprx -p 5599 -a -n 100000000 -t 3600 > /data/canary/log/live.log 2>/dev/null &
                             /data/canary/bin/telemetry -h 127.0.0.1 -p 5599 >/dev/null 2>&1 & echo $! > /data/canary/log/live_tel.pid'
ssh -o BatchMode=yes qnx-kvm tail -f /data/canary/log/live.log | python3 host/dashboard/dashboard.py --stdin
ssh -o BatchMode=yes qnx-kvm 'kill $(cat /data/canary/log/live_tel.pid); slay -f canary_udprx'   # when done
```

The default telemetry instance keeps running meanwhile. The second one doubles the network load
on the target ([measured](evidence/2026-11-25_v1_trace.md)), so I never use it during
measurements.

## Driving it by hand

In the QNX shell (`ssh qnx-kvm`), the model manager serves a small control surface under
`/dev/canary`, so `cat` and `echo` are the whole API:

```sh
cat /dev/canary/status                                # who commands, models, shadow score, counters, events
echo /data/canary/models/v4.cnry > /dev/canary/deploy # validate v4, start it and run it in shadow
echo 16 > /dev/canary/kick                            # push the cart: 16 N for 100 ms ("<N> [ms]")
echo 1 > /dev/canary/rollback                         # roll back the active model by hand
echo "v2 hang" > /dev/canary/fault                    # hang | clear | crash | nan | spike | slow <ms> | open_actuator
echo reset=1 > /dev/canary/config                     # stand the pendulum up again after a fall
cat /dev/canary/config                                # deadlines and thresholds
```

`sh /data/canary/scripts/rec_demo.sh` records the demo from the video: v3 rejected in shadow, v4
promoted, the push and the rollback. `sh /data/canary/scripts/rec_nocanary.sh` records the same
push without Canary. Both save their telemetry for `--replay`.

## See each QNX feature at work

Each row of the README's "Why QNX" tables, with the command or test that shows it. The
commands run in the QNX shell (`ssh qnx-kvm`) unless they start with `make`.

| Mechanism | How to see it |
| --- | --- |
| One process per model version | `echo "v2 crash" > /dev/canary/fault`: the verified controller commands in the same cycle, and HAM brings the model back |
| `SCHED_FIFO` priorities and the unprivileged priority ceiling (`procnto -P 21`) | `make status`; `test_iso1.sh` (priorities 21 to 100 are refused) |
| Periodic pulse timer on an absolute schedule | `cat /dev/canary/status` (the `wake_late` histogram and `platform_faults`) |
| Synchronous message passing | `cat /dev/canary/status` (`rtt_us` p50, p99 and max for each link) |
| `TimerTimeout()` on every send | `echo "v2 hang" > /dev/canary/fault`; `test_sup2_hang.sh`; the [kernel trace](evidence/2026-12-02_qnx1_hang_trace.md) |
| `_NTO_CHF_FIXED_PRIORITY` on the model's channel and on `/dev/canary` | `test_qnx3_inherit.sh fixed\|inherit load\|noload`; `test_ham3_sup.sh` section 1 (a request written from a shell at 10 is served at 30) |
| Caller threads and a receive deadline on the loop's own channel | `test_tmo_starved.sh` (case E: 0 cycles lost); `tmo_minimal` |
| Channels without `_NTO_CHF_UNBLOCK`, and the watchdog | `test_review.sh` (the hostile-server cases, run with `hostile_ai`) |
| Pulses between threads | `cat /dev/canary/status` (`loop_max_us`, `overruns`) |
| Shared memory with a seqlock | `canary_stat` |
| Resource manager | `ls -l /dev/canary`; every step of `make demo` |
| `posix_spawn()` with credentials, scheduling and a security type | `pidin -p ctrl_ai -F "%a %p %N"` |
| Abilities and limits | `test_iso1.sh` sections 1 to 3; `ctrl_ai -T` |
| `ConnectClientInfo()` on every message | `echo "v2 open_actuator" > /dev/canary/fault` on an image without a security policy; `test_iso1.sh` section 4 |
| Security policy | `echo "v2 open_actuator" > /dev/canary/fault`, then `cat /dev/secpolgenerate/errors`; `test_iso1.sh` section 5 |
| High Availability Manager, attached by pid | `test_ham1.sh` (a model); `test_ham3_sup.sh` (the supervisor, after `kill -9`) |
| HAM notify pulses | `test_sup8_ham2.sh` |
| `ConnectServerInfo()` | `echo "v2 crash" > /dev/canary/fault` twice: the second one finds the restarted pid |
| slog2 | `make logs` |
| Kernel event trace and the System Profiler | `target/scripts/trace_hang.sh`; the `.kev` file is in `docs/evidence/qnx1_trace/` |
| Image customization with `mkqnximage` | `make image` (the script checks that each option reached the build) |
| `on -C` and `on -p` | `test_qnx3_inherit.sh`, `test_tmo_starved.sh` |

## Alternative: macOS with QEMU TCG

The same image runs under QEMU's x86 emulation on a Mac. Every target command then takes
`TARGET=tcg`, which uses the ssh alias `qnx` (the guest's ssh port, forwarded by QEMU) and the
`qemu` platform profile, whose platform-fault threshold is 2,000 µs. The guest reaches the Mac as
`10.0.2.2`, so the dashboard runs there with no configuration. Everything works the same way,
but the timing does not: TCG sometimes stalls a virtual CPU and makes a good model look slow (see
[KVM against TCG](RESULTS.md#kvm-against-tcg)).

## Tests

`make test` runs the host unit tests: the cart-pole dynamics, the supervisor's rules, CRC,
SHA-256 and the model file format. The tests below run on the target, each with
`ssh qnx-kvm sh /data/canary/scripts/<name>`. `scripts/regression.sh <label>` runs all of them:
first one smoke run of each, then the batches, stopping at the first failure. With
`NONBLOCK="<tests>"`, the tests listed run last instead, and their result is recorded without
stopping the regression (for a failure that the previous release has too).

| Test | What it checks |
| --- | --- |
| `test_sup2_hang.sh` | a hung model: the verified controller commands in the same cycle |
| `test_sup3_faults.sh` | the four per-cycle checks and the recovery hysteresis |
| `DEPLOY=1 test_sup56.sh` | shadow, promotion, probation and rollback through `/dev/canary` |
| `test_ai5_faults.sh` | every fault of the real model (`hang`, `nan`, `spike`, `slow`, `crash`) and the switch timing counters |
| `test_ham1.sh` | HAM brings back a crashed or a hung model |
| `test_sup8_ham2.sh` | HAM's death pulse, and the supervisor reconnecting by itself |
| `test_ham3_sup.sh` | HAM restarts a killed supervisor with the verified controller in command, and `/dev/canary` is served at a fixed priority |
| `test_mm3.sh` | model instances without a role are terminated |
| `test_iso1.sh` | the model's isolation: user, abilities, limits, priority ceiling, per-message checks and the security policy |
| `test_bb.sh` | black box cost, events, and surviving a `kill -9` of the supervisor |
| `test_kick.sh` | `/dev/canary/kick` with and without a duration, and invalid input refused |
| `test_plt5_reset.sh` | the plant falls past its limits, stays frozen, and `reset=1` stands it up |
| `test_review.sh` | the code review's reproducers |
| `test_qnx3_inherit.sh`, `test_tmo_starved.sh` | the two kernel findings |
| `rec_demo.sh`, `rec_nocanary.sh`, `canary_demo.sh` | the demo with Canary, the demo without it, and the video's sequence with a check at every step |

## Repository layout

| Path | What |
| --- | --- |
| `common/` | `params.json`, the single source of parameters; the cart-pole dynamics shared by the plant and the twin; the rules; shared headers |
| `target/` | the QNX processes (`plant_sim`, `supervisor`, `ctrl_safe`, `ctrl_ai`, `model_mgr`, `actuator_drv`, `blackbox`, `telemetry`), `target/lib`, tools and on-target scripts |
| `host/` | Python: LQR design, model training and export, the dashboard, the black box verifier and the trace tools |
| `image/` | the QNX image: options, security policy and boot snippet |
| `scripts/` | the non-interactive scripts behind the Makefile |
| `tests/` | host unit tests |
| `docs/` | [architecture](ARCHITECTURE.md), [results](RESULTS.md), [quality](QUALITY.md), [MISRA deviations](MISRA_DEVIATIONS.md) and the [evidence](evidence/) |
