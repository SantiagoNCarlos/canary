# Reproducibility from a clean clone (2026-12-02)

**Question:** can someone who only has the repository, the QNX SDP 8.0 and a Linux host with KVM
build the image, deploy Canary and run its checks by following the documented steps, without
anything from our working tree?

**Answer: yes on KVM, after the fixes below (commits `977bb2d`, `54be4b2`).** On TCG (macOS) the
same steps work; 5 of 6 `test_sup56` runs pass, the known TCG jitter (section "TCG run").

## Method

- `git clone https://github.com/SantiagoNCarlos/canary.git` into a new directory (`99694e3`,
  later pulled to `54be4b2` once the fixes were pushed). No file was copied from the working
  tree: no `common/params.local.json`, no `build/`, no venv.
- Only the documented steps: `image/README.md`, the Makefile, `scripts/`.
- A new, empty mkqnximage project directory; the image projects already in use were not used for
  the KVM run.

## What was missing or wrong, and the fix

| # | Step | Problem | Fix |
| --- | --- | --- | --- |
| 1 | Create the image project | `image/README.md` started from an existing project (`~/qnxvm/x86`). In an empty directory with `local/` already copied in, `mkqnximage` refuses to build without `--force`. | `make image` (`scripts/mkimage.sh`, ENV-4) creates or updates the project in `IMAGE_DIR` (default `~/canary-image`). |
| 2 | Root ssh into the guest | Without `--ssh-ident`, the image has no key for root (`OPT_SSH_IDENT='prompt'`), so no `make` target can reach it. Nothing said so. | `mkimage.sh` passes the user's public key (`SSH_IDENT`, default `~/.ssh/id_ed25519.pub`). |
| 3 | ssh alias | Each build generates a new host key. The README's alias does not disable host-key pinning, so with `BatchMode` the second image fails with "Host key verification failed". | `image/README.md` gives the alias with `StrictHostKeyChecking no` and `UserKnownHostsFile /dev/null` (now also in docs/BUILD.md). |
| 4 | Booting under KVM | `boot-kvm.sh` only read `~/qnx-qemu/x86/src` (our two-machine layout). | `SRC` and `DIR` variables; on a single host: `SRC=~/canary-image/output`. |
| 5 | Copying the image to another host | `scp` of the 150 MB disk took over 5 min over our link. | Documented: `gzip -1` stream over ssh, about 30 MB, about 1 min. |
| 6 | Deploying | `make deploy` silently copied no models when `build/models/` was empty, and the demo then failed. | Warning that points to `make models` (`image/README.md` lists it). |
| 7 | Telemetry destination | With no `params.local.json`, `make deploy` warned as if something were wrong. On a single host, the default `10.0.2.2` is right (the machine running QEMU). | The note explains when the default is right. |
| 8 | `TARGET` default | `deploy.sh` run directly defaulted to `tcg`, the Makefile to `kvm`. | Both `kvm`. |
| 9 | SDP path | The HAM files were taken from `$(HOME)/qnx800` even with another SDP sourced. | `QNX_SDP` / `QNX_TARGET`. |
| 10 | Unsynced writes | Killing QEMU right after a deploy can lose files. | `make deploy` ends with `sync` (`make secpol` already did). |
| 11 | Dedicated AI user | `ctrl_ai` ran as `user1` (uid 1001) of the default image. | The image names uid 1001 `canary_ai` (no code change: the uid is the same). |
| 12 | Boot ready | Canary had to be started by hand after every boot. | Opt-in autostart: `AUTOSTART=1 make deploy`, image snippet. |

## KVM run (Linux server, `TARGET=kvm`)

Steps, from the clone:
1. `make target`, `make test`: clean build (no warnings), 25 tests OK (10 skipped until
   `make models`).
2. `make models`: v2, v3, v4 in 35 s. **Identical** (SHA-256) to the working tree's models: the
   training is deterministic.
3. `make image` into an empty directory: 13 s. The script's checks passed: `procnto -P 21`,
   `canary_ai` uid 1001, secpolgenerate, autostart snippet.
4. The image was copied to the server (backup of the previous one: `src.bak-2026-12-02-secpol`)
   and QEMU restarted. The guest was up within 10 s.
5. `make check-target`, `AUTOSTART=1 make deploy`, `make secpol`, QEMU restart.
6. **After that restart Canary was already running**: `autostart.log` lists every process,
   `mode=AI active=v2`, and `ctrl_ai` runs as uid 1001 = `canary_ai`.

| Check | Result |
| --- | --- |
| `DEPLOY=1 test_sup56.sh` | **PASS**; v4 rolled back by rule (c) |
| `test_iso1.sh` (ISO-1/2/3, secpol section included) | **PASS**, 54 checks |
| `rec_demo.sh` | v3 rejected (rollouts), v4 promoted, rolled back by **(c)**, 0 V1; 3 platform faults (worst 8.1 ms), the open-mode cost (`2026-12-02_secpol_open_jitter.md`) |
| `make demo` (TST-2, with the black box check on the host) | **DEMO: PASS**: the dump verifies with 14 anchors; one changed byte is detected |

Raw data: `runs_2026-12-02_repro/*_kvm.txt`.

## TCG run (macOS host, `TARGET=tcg`)

The Mac's TCG image comes from `~/qnxvm/x86` in the build VM; `boot-x86.sh` copies it when it is
newer. That project was rebuilt with `make image` (it already existed, so the script only added
`canary_ai` and the autostart snippet), and QEMU was restarted with the two allowed `mac`
commands. Then, from the clone: `make TARGET=tcg deploy` (the platform stamp rebuilt everything
with the `qemu` profile, 2000 µs), `make TARGET=tcg secpol`, restart.

| Check | Result |
| --- | --- |
| first `DEPLOY=1 test_sup56.sh` | **FAIL**: two AI timeouts were blamed on the model (V1, rule (a)): v4 was rejected in shadow by (a) instead of (b)/(c), and v2 was rolled back on probation |
| `sup56_batch.sh`, 5 more runs | **5/5 PASS**, 0 V1 blamed, 1 AI timeout, 3009 platform faults; v4 caught by (b) 4, (c) 1 |
| `rec_demo_batch.sh`, 3 runs | v4 rolled back 3/3, by (b) 1, (c) 2; 9/9 dashboard events; 0 V1 blamed; 53–97 platform faults per run |

This is the known TCG behaviour, not a reproducibility problem: QEMU emulates x86 on Apple Silicon,
and a stalled vCPU sometimes makes the AI miss its deadline while the supervisor's tick is on
time, which the supervisor cannot tell from a slow model. The same code gave 16/20 PASS on TCG
before (`2026-12-02_kvm_vs_tcg.md`); here 5 of 6. KVM is the reference target.

Raw data: `runs_2026-12-02_repro/*_tcg*.txt`.

## What a judge still needs from outside the repository

- The QNX SDP 8.0 with a license, and the HAM package from the QNX Software Center.
- A Linux x86_64 host with `/dev/kvm`, `qemu-system-x86_64` and `tmux` (or macOS with QEMU for
  TCG, without the timing claims).
- An ssh key pair, and the `qnx-kvm` alias in `~/.ssh/config`.
- Python 3.10+ for the host side (`make host` creates the venv).
