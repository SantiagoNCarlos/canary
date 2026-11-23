# Evidence: V1-V4 validation and recovery hysteresis (2026-11-23, QEMU x86_64)

Command: `ssh qnx sh /data/canary/scripts/test_sup3_faults.sh`
(`target/scripts/test_sup3_faults.sh`, fake AI = `target/tools/fake_ai.c`).
Envelope from `host/train/lqr.py`: c_max = 40.99 (largest level set of V = x^T P x inside
|theta| <= 0.35 rad and |x| <= 2 m), c_in = 0.5 c_max = 20.50, T_recover = 100 ticks.

| Step | mode | evidence |
| --- | --- | --- |
| good AI | AI | `viol V1=0 V2=0 V3=0 V4=0` |
| `nan` injected | SAFE | `V2=34 switch_reason=0x2 switches=1` |
| nan cleared + 0.6 s | SAFE | still SAFE: T_recover not elapsed |
| nan cleared + 1.6 s | AI | `recover_tick=392` |
| `spike` (+8 N) injected | SAFE | `V3=33 switch_reason=0x4 switches=2` |
| spike cleared + 1.6 s | AI | `recover_tick=599` |
| destabilizing AI (`fake_ai -g -1`, u = +Kx) active ~8 s with 2 N kicks | SAFE/AI cycling | `V4=14 switch_reason=0x8 switches=5`, plant `flags=OK` (never CRASHED) |

slog2 for the destabilizing run:
```
-> AI at tick 515
AI rejected (V-bits 0x8, errno 0, u=-6.009466) at tick 532 -> SAFE
-> AI at tick 679
AI rejected (V-bits 0x8, errno 0, u=6.363557) at tick 687 -> SAFE
-> AI at tick 800
AI rejected (V-bits 0x8, errno 0, u=6.281216) at tick 825 -> SAFE
```

Reading: plain Simplex keeps the plant safe but keeps handing control back to a bad
model every T_recover. That is exactly why Canary adds shadow evaluation (SUP-5): a
model like this one must never be promoted in the first place.

## Real v3 model forced as the active controller

`ctrl_ai -m v3.cnry -n v3` + `supervisor -a v3`, 10 s, plant sampled every 0.5 s:

```
plant: tick=1160 ... theta=-0.0347 ... flags=OK
supervisor: ... viol V1=0 V2=0 V3=0 V4=5 switch_reason=0x8 switches=5
crashed_seen=0
AI rejected (V-bits 0x8, errno 0, u=-0.704973) at tick 515 -> SAFE
AI valid and V(x) < c_in for 100 ticks -> AI at tick 672
AI rejected (V-bits 0x8, errno 0, u=-0.705029) at tick 742 -> SAFE
...
```

v3's +2.5 N bias drags the cart towards x = -0.85 m, which leaves the V <= c_max
ellipsoid; V4 catches it every time and the plant never crashes.
