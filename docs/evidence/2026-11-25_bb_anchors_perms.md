# 2026-11-25 - Black box: root-only permissions and external anchors; image with procnto -P 21

## procnto -P 21 (ISO-1, `43dfe65`)

`procnto -P <n>` sets the unprivileged priority range to 1..n−1 (default 64, i.e. 1..63), so `-P 21` is what keeps `ctrl_ai` (uid 1001) at 20 at most; `-P 20` would stop it from running at 20.

The SDP's `mkqnximage` has a supported hook for extra procnto options (`PROC_OPTIONS` from an `opt_script`). Canary adds:

- `image/local/opt_defaults/canary`, which declares `--unpriv-prio`;
- `image/local/opt_scripts/opt_unpriv_prio`, which writes `PROC_OPTIONS="-P <n>"`.

**Rebuild.** `~/qnxvm/x86` was backed up to `~/qnxvm/x86-backup-2026-11-25` first, then rebuilt with `mkqnximage --unpriv-prio=21`. The boot line is now `procnto-smp-instr -mr -d 0777 -u 0777 -P 21`; every other option is unchanged.

**On the old image** (QEMU not restarted yet), `test_iso1.sh` already passes the checks that do not depend on the ceiling:

- `model_mgr` raises a new 1001 instance from 15 to 20 with `SchedSet`;
- a hung shadow serving a prio-25 request stays at **20f** (`_NTO_CHF_FIXED_PRIORITY`: no inheritance).

It fails, as expected, on the priority probe (21..63 accepted) and on the `-P 21` check.

## Root-only black box (BB-2, `ee3e009`)

| Object | Mode |
| --- | --- |
| `/canary_bb` (shm) | 0600 root (`fchmod` also fixes an older object) |
| `/data/canary/bb` | 0700 root |
| every dump | created 0600 |

`test_bb.sh` as uid 1001: `shm_open(/canary_bb)` → Permission denied; `cat` of the shm and of a dump, and `ls` of the directory, all fail.

## External anchors (BB-3, `0d88e49`)

Every second `blackbox` publishes the newest record's seq and hash:

- in slog2: `blackbox: anchor seq N hash H`;
- as a UDP line to the telemetry host and port: `CNRYA seq= tick= t_ns= hash=`. `host/anchor_log.py` stores these on the Mac.

`host/bbverify.py --anchors FILE` checks every anchor that falls inside a dump.

| Case | Result |
| --- | --- |
| host test: record 150 changed, whole tail re-hashed | chain consistent; ANCHOR MISMATCH at seq 199, last good anchor 99 |
| QEMU: untouched event dump / latest.bin | 14 / 15 anchors match |
| QEMU: real latest.bin, record seq 71693 changed and 750 records re-chained | plain bbverify: "chain OK"; with `--anchors`: ANCHOR MISMATCH at seq 71781, last good anchor 71676 (exit 1) |

**Limits.**

- The slog2 copy of the anchors lives on the target and disappears when `blackbox` exits. `make bbfetch` must therefore run while the system is up.
- An attacker with root on the target could also rewrite slog2. The copy that really counts is the one sent off the target over UDP, which needs the Mac listener (TEL-1 is still on the human's side).
