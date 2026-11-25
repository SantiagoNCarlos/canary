# QNX image additions for Canary

`mkqnximage` extensions (copy them into the image project, e.g. `~/qnxvm/x86/local/`):

| File | What |
| --- | --- |
| `local/opt_defaults/canary` | declares `--unpriv-prio=default\|<n>` |
| `local/opt_scripts/opt_unpriv_prio` | turns it into `procnto -P <n>` (via `PROC_OPTIONS`) |

Canary builds with `--unpriv-prio=21`. `procnto -P <n>` makes `1..n-1` the priority range of
unprivileged processes (the default 64 gives 1..63). With 21, `ctrl_ai` (uid 1001) runs at its
priority 20 and cannot raise itself above it, so it can never preempt the safety path
(`ctrl_safe` 50, supervisor 55, actuator 58, plant 60, all root). See ISO-1 in the brief.

```sh
cp -r image/local/* ~/qnxvm/x86/local/
cd ~/qnxvm/x86
# an existing local/options only knows the options it was created with:
grep -q OPT_UNPRIV_PRIO local/options || printf "OPT_UNPRIV_PRIO='default'\nDEF_OPT_UNPRIV_PRIO='default'\n" >> local/options
source ~/qnx800/qnxsdp-env.sh
mkqnximage --unpriv-prio=21
grep procnto output/build/ifs.build    # ... procnto-smp-instr -mr -d 0777 -u 0777 -P 21
```

Then restart QEMU so that it boots the new `output/` (on the Mac, `boot-x86.sh` copies it), and run
`make deploy` again: `/data` is a fresh partition after a rebuild.

## Keeping `/data` across QEMU restarts

The Mac's `~/qnx-qemu/boot-x86.sh` copies the image from the VM on every boot. Since 25/11 it uses
`rsync -a -u --delete` (was `rsync -a --delete`; backup: `boot-x86.sh.bak-2026-11-25`), so the disk
QEMU has written to is kept, and a rebuilt image, which is newer, still replaces it. `/data` (deployed
binaries, models, black box dumps) therefore survives a restart, but not an image rebuild.
