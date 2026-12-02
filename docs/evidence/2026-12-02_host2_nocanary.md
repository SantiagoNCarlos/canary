# HOST-2: "without Canary" (QEMU/KVM, 2026-12-02)

**What it shows.** v4 is the model that Canary rolls back on probation. Here it drives the
actuator directly: no supervisor, no ctrl_safe, no validation, no black box. It balances in
calm conditions. The demo kick of `rec_demo.sh` (`echo 16 > /dev/canary/kick`, 16 N for
100 ms) follows, and the pole falls.

**How.**
- `sh /data/canary/scripts/rec_nocanary.sh [out.log] [ver]` on the target.
- It runs `canary_start.sh` with `NOCANARY=v4`, which starts plant, actuator, model_mgr (which
  spawns ctrl_ai v4 as usual) and telemetry, plus `canary_direct -a v4` in place of the
  supervisor, ctrl_safe and the black box.
- `target/tools/canary_direct.c` is the naive integration. Every 10 ms, at the supervisor's
  priority, it reads the plant state, asks `canary/ai/v4` for u with the same D_ai, and sends u
  to the actuator. If the model misses its deadline, the previous u is kept.
- For the dashboard, `canary_direct` publishes `/canary_sup` with `mode=AI` and `act=v4`, so
  the live dashboard shows the AI in command and the pole falling. Like `rec_demo.sh`, the
  script also records every datagram (`2026-12-02_nocanary_demo.log`), which plays back with
  `host/dashboard/dashboard.py --replay`.
- The script prints PASS when the plant's first |θ| > π/2 comes after the kick. `plant_sim`
  then flags CRASHED (`pflags=2`) and freezes.

**Five runs** (`runs_2026-12-02_host2/`): **5/5 PASS**.

| Run | Kick (plant tick) | CRASHED (plant tick) | After the kick | AI timeouts |
| --- | --- | --- | --- | --- |
| 1 | 413 | 550 | 1.37 s | 0 |
| 2 | 414 | 550 | 1.36 s | 0 |
| 3 | 413 | 545 | 1.32 s | 0 |
| 4 | 414 | 550 | 1.36 s | 0 |
| 5 | 414 | 550 | 1.36 s | 0 |

- **The live dashboard on the Mac**, which gets the KVM guest's telemetry over Tailscale,
  received every run: run 1 had 479 datagrams with `act=v4`; runs 2 to 5 had 443 each, of which
  ~136 had CRASHED.
- **The fall in run 1.** After the kick, v4's output saturates at ±8–9 N and the oscillation
  grows. The cart runs to x = −1.9 m, and the pole passes π/2 1.37 s after the kick.
- **The same kick with Canary** (`rec_demo.sh`, 10/10 on KVM): v4 is rolled back by rule (c)
  about 40 ms after the kick, and the plant never crashes.
