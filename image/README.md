# The QNX image Canary runs on

Canary runs on QNX 8.0 x86_64 under QEMU. The image is built with the SDP's `mkqnximage`, with
a few options and two small additions from this directory. `make image` does all of it (ENV-4).

## Build it

Needs: QNX SDP 8.0 (`~/qnx800`, or set `QNX_SDP`), with the HAM package
`com.qnx.qnx800.target.os_services.ham` installed from the QNX Software Center, and an ssh key
pair (`ssh-keygen -t ed25519` if you have none).

```sh
make image            # IMAGE_DIR=~/canary-image by default; SSH_IDENT=~/.ssh/id_ed25519.pub
```

`scripts/mkimage.sh` creates the mkqnximage project in `$IMAGE_DIR` (or updates an existing one),
then builds it with:

| Option / file | What | Requirement |
| --- | --- | --- |
| `--type=qemu --arch=x86_64 --cpu=2 --ram=1G` | the QEMU x86_64 target | |
| `--ssh-ident=<your key>.pub` | root login over ssh with your key; every `make` target uses it | ENV-6 |
| `--unpriv-prio=21` (`local/opt_defaults/canary`, `local/opt_scripts/opt_unpriv_prio`) | `procnto -P 21`: unprivileged processes get priorities 1..20 only | ISO-1 |
| `--users=root:qnxuser:canary_ai:...` | the dedicated unprivileged user of the AI, `canary_ai`, uid/gid 1001 | ISO-1 |
| `--secpol=open --policy=image/secpol/canary.pol` | security policies, secpolgenerate in open mode | ISO-3 |
| `snippets/post_start.canary` → `local/snippets/post_start.custom` | starts Canary at the end of the boot if `/data/canary/autostart` exists | ENV-4 |

With `-P 21`, `ctrl_ai` (uid 1001) runs at its priority 20 and cannot raise itself above it, so it
can never preempt the safety path (`ctrl_safe` 50, supervisor 55, actuator 58, plant 60, all
root). The script checks that each option reached the build and prints where the image is:
`$IMAGE_DIR/output/` (`ifs.bin`, `disk-qemu`, `disk-qemu.vmdk`, `di.params`, `build/build.date`).

Each build generates a new ssh host key, so the ssh alias of the target must not pin it (below).

## Boot it with KVM (Linux x86_64 host)

Needs `/dev/kvm`, `qemu-system-x86_64` and `tmux`. On the machine that built the image:

```sh
SRC=~/canary-image/output tmux new -d -s qemu-kvm scripts/kvm/boot-kvm.sh
tmux attach -t qemu-kvm        # serial console (detach: ctrl-b d; quit QEMU: ctrl-a x)
```

`boot-kvm.sh` copies the image into `~/qnx-qemu/x86/output` (set `DIR` to change it) only when
`build.date` changes, so a restart without a new build keeps `/data`. QEMU forwards the guest's
ssh to `127.0.0.1:2222` only. Add this alias to `~/.ssh/config` (`make` uses `qnx-kvm` with the
default `TARGET=kvm`):

```
Host qnx-kvm
  HostName 127.0.0.1
  Port 2222
  User root
  StrictHostKeyChecking no
  UserKnownHostsFile /dev/null
  LogLevel ERROR
```

If QEMU runs on another machine than the build, copy `ifs.bin`, `disk-qemu`,
`disk-qemu.vmdk`, `di.params` and then `build/build.date` into `~/qnx-qemu/x86/src/` there (the
default `SRC`), run `boot-kvm.sh` on it, and add `ProxyJump <that machine>` to the alias. The disk
is 150 MB of mostly zeros: `gzip -1 -c disk-qemu | ssh <host> 'gunzip > qnx-qemu/x86/src/disk-qemu'`
sends about 30 MB.

## First boot: deploy and install the policy

`/data` is a fresh partition on every new image.

```sh
make check-target                 # target ok (qnx-kvm)
make models                       # v2, v3, v4 into build/models/ (deterministic, ~1 min)
make deploy                       # binaries, scripts, models, HAM; AUTOSTART=1 also starts Canary at boot
make secpol                       # compile canary.pol into /data/var/secpol, sync
# restart QEMU so that secpolgenerate loads the policy:
tmux kill-session -t qemu-kvm
SRC=~/canary-image/output tmux new -d -s qemu-kvm scripts/kvm/boot-kvm.sh
```

Then `make demo` (or `make demo N=3`) runs the video's sequence with its checks (TST-2).

## Security policy for the AI (ISO-3)

The image runs secpolgenerate in "open" mode, with Canary's base policy. `make secpol` does three
things:
- compiles `image/secpol/canary.pol` into `/data/var/secpol/secpol.bin`, the base policy that
  secpolgenerate loads with `-S`;
- appends `type canary_ai_t restricted` (`image/secpol/secpolgenerate.config`) to
  `/data/var/secpol/config`;
- syncs.

secpolgenerate reads both files at boot only. From then on:
- every `ctrl_ai` runs as `canary_ai_t`: `model_mgr` sets it at spawn, and HAM's restart line
  goes through `canary_exec -t canary_ai_t`;
- that type is held to `canary.pol`, while the rest of the system stays unrestricted;
- each refused check is listed in `/dev/secpolgenerate/errors` and slog2.

To change the policy later, edit `canary.pol`, run `make secpol` and restart QEMU; no rebuild
is needed. Check it with `sh /data/canary/scripts/test_iso1.sh` (section 5).

Open mode is the development mode: secpolgenerate learns from the kernel trace, and that delays
an occasional tick by up to ~11 ms shortly after a process start
(`docs/evidence/2026-12-02_secpol_open_jitter.md`). The supervisor counts those as platform
faults, never as model faults. A production image would load a complete compiled policy in
`--secpol=secure` mode, without secpolgenerate (ISO-4, not built).

## Sync before stopping QEMU

Killing QEMU loses whatever QNX has not flushed to the disk yet. `make deploy` and `make secpol`
end with a `sync`; after anything else that writes to `/data` (a test that leaves black box
dumps, `AUTOSTART`), run `ssh qnx-kvm sync` before stopping QEMU.

## QEMU TCG on macOS (alternative)

The same image runs under QEMU TCG (`TARGET=tcg`, ssh alias `qnx`, platform profile `qemu`). The
guest reaches the host as `10.0.2.2`. TCG emulates x86 and jitters by about +/-3 ms, so the KVM
target is the reference.
