# ISO-2: every trusted server accepts only its legitimate clients (QEMU/KVM, 2026-12-02)

## Why ISO-2 was redefined

The first criterion was "`procmgr_ability()` makes `open_actuator` end in `EACCES`/`EPERM`".
No ability guards connecting to a channel and sending it a message, so that criterion cannot
be met. `PROCMGR_AID_CONNECTION` covers only pulses; see `2026-12-02_iso3_secpol.md`.

The new criterion, set by the human on 02/12:
- Each server checks its client with what the kernel says about it, and refuses everything
  else.
- `open_actuator` must end DENIED on the current image, without secpol.

## Mechanism

**The four message servers** are `actuator_drv`, `plant_sim`, `ctrl_safe` and the
supervisor's channel. Each one calls `ipc_client_ok()` (`target/lib/ipc.c`) right after
`MsgReceive()`, for every message (`rcvid > 0`):
- `ConnectClientInfo(info.scoid, &ci, 0)` returns the sender's credentials, as the kernel
  holds them. The client cannot forge them.
- The server accepts only `ci.cred.euid == 0`. Every legitimate client of these servers runs
  as root: the supervisor, plant_sim, actuator_drv and model_mgr. Only `ctrl_ai` runs
  unprivileged (`iso.uid` 1001).
- Anything else gets `MsgError(rcvid, EPERM)` and a rate-limited slog2 warning: the pid, uid
  and euid, and how many were refused so far.
- Pulses (`rcvid == 0`) carry no reply and are not checked. Sending a pulse to another uid's
  channel needs `PROCMGR_AID_CONNECTION`, which `ctrl_ai` has denied and locked (ISO-1).

**`model_mgr`'s resource manager** (`/dev/canary/*`) has a custom `io_open`. It calls
`ConnectClientInfo(ctp->info.scoid, ...)` and returns `EPERM` for any euid other than 0.
The file modes stay as a second layer.

**The fixed-size credential struct.** `struct _client_info` has a fixed size: its group list
is `__NGROUPS_MAX` entries long. So the check allocates nothing, and the loops keep their
real-time hygiene.

**Docs (QNX SDP 8.0).**
- `ConnectClientInfo()`:
  https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/connectclientinfo.html
- `name_open()`:
  https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/n/name_open.html
- `ConnectAttach()`:
  https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/connectattach.html

## Finding: the line of defence is the message, not the connection

`name_open()` from the AI's uid **succeeds**: the client gets a coid. The 8.0 page lists no
`EPERM` error for `name_open()`. The server sees no message for it either: `actuator_drv`'s
refusal counter grows only by the messages the client sent.

`ConnectAttach(0, pid, chid)` also needs no consent from the server.

So a server cannot refuse the *connection*. It refuses every *message* on it, and that is
where ISO-2 acts. Refusing the connection itself is what secpol adds
(`allow ... :channel connect`, ISO-3).

## Verification (`target/scripts/test_iso1.sh`, section 4, KVM)

`canary_isoprobe` runs as root and resolves each server's pid and chid. It then drops to
1001:1001 and tries both paths to every server: `name_open` + `MsgSend`, and the bypass
`ConnectAttach(pid, chid)` + `MsgSend`.

```
canary/actuator    name_open (connected) + MsgSend: DENIED (Operation not permitted)
canary/actuator    ConnectAttach + MsgSend: DENIED (Operation not permitted)
canary/plant       name_open (connected) + MsgSend: DENIED (Operation not permitted)
canary/plant       ConnectAttach + MsgSend: DENIED (Operation not permitted)
canary/ctrl_safe   name_open (connected) + MsgSend: DENIED (Operation not permitted)
canary/ctrl_safe   ConnectAttach + MsgSend: DENIED (Operation not permitted)
canary/supervisor  name_open (connected) + MsgSend: DENIED (Operation not permitted)
canary/supervisor  ConnectAttach + MsgSend: DENIED (Operation not permitted)
canary_isoprobe: every attempt DENIED (EPERM)
PASS: as the AI's uid: every message to actuator, plant, ctrl_safe and supervisor (after name_open or a direct ConnectAttach) ends in EPERM
PASS: as the AI's uid: /dev/canary/status cannot be opened
PASS: as the AI's uid: /dev/canary/kick cannot be opened
ctrl_ai: v2 open_actuator: name_open(canary/actuator) ALLOWED, command refused: Operation not permitted
actuator_drv: refused pid 116977695 (uid 1001, euid 1001): not a legitimate client (ISO-2), 3 refused so far
PASS: open_actuator fault: the running v2 is DENIED (its command gets EPERM), logged by ctrl_ai
PASS: actuator_drv logged the refused client
PASS: the supervisor still flies v2 (its own calls are accepted)
RESULT: PASS
```

The same `open_actuator` fault on the image before this change logged "command accepted"; see
`2026-12-02_iso3_secpol.md`. It now ends in `EPERM` and appears in two logs: `ctrl_ai`'s and
`actuator_drv`'s.

The full run is in `runs_2026-12-02_iso2/test_iso1.txt`. The regression is in the same
folder.

## Regression: does the check per message cost anything?

Same build, on KVM:
- **5 × `test_sup56.sh`:** 5/5 PASS, v4 rolled back by rule (c) every time. 0 V1 blamed on a
  good model, 0 platform faults, 0 AI timeouts. 2 AI replies ≥ 1 ms in ~17,000 replies, none
  ≥ 2 ms; the AI-caller baseline was 1 in ~67,000.
- **3 × `rec_demo.sh`:** 3/3 v4 rolled back by rule (c), dashboard events 9/9 sent.

Raw data: `runs_2026-12-02_iso2/test_sup56_5runs.txt` and `rec_demo_3runs.txt`.
