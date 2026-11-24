# AI-4: demo models and demo kick calibration

Date: 2026-11-23. Host-side (Python, numpy), same dynamics as `common/cartpole.c`.
Reproduce: `make models && make kick-sweep` (`host/train/kick_sweep.py`), tests in
`tests/host/test_models.py` and `tests/host/test_lqr.py`.

## Envelope levels (section 4.5)

`host/train/lqr.py` now computes the empirical region of attraction of `ctrl_safe`:
the largest level c of V = x^T P x such that the saturated LQR, in the nonlinear
simulation, brings 600 states sampled on {V = c} back to upright without leaving
{V <= c} or crashing (bisection, fixed seed).

| Level | Value | Meaning |
| --- | --- | --- |
| `c_roa` | 351.3 | recoverable set R |
| `c_max` | 281.0 | `roa_margin` (0.8) x `c_roa`: V bound of the envelope E |
| `c_box` | 41.0 | largest level set inside the box abs(theta) <= 0.35, abs(x) <= 2 (the old `c_max`) |
| `c_in` | 20.5 | `c_in_ratio` x min(`c_max`, `c_box`): recovery hysteresis, unchanged |

At 2 x `c_roa` the LQR no longer recovers from every sampled state (`test_lqr.py`).

## Demo models

| Model | How | Shadow rollouts (rho = 0.15) | Demo kick (16 N, 100 ms) |
| --- | --- | --- | --- |
| v2 | LQR clone, wide data | 100 % | recovers, never leaves E |
| v3 | v2's data, labels +7 N (was +2.5 N: with the larger envelope its 0.85 m drift no longer left E) | 0 % | - |
| v4 | clone, on small angles, of an LQR designed for a pole **4x shorter** (`demo.v4_pole_factor` = 0.25): sim-to-real gap | 100 % | **diverges** |

Factor choice: an LQR designed for a longer pole (factor 6) gave a range of only
[23, 24] N; factor 0.25 gives a poorly damped controller that is fine near upright and
falls after a medium kick.

## Kick sweep

![kick sweep](2026-11-23_kick_sweep.png)

(CSV: `2026-11-23_kick_sweep.csv`.)

```
ctrl_safe: recovers up to 24.25 N, diverges from 24.5 N;  at the demo kick: recovers (peak |theta| 0.159 rad)
v2       : recovers up to 24.25 N, diverges from 24.5 N;  at the demo kick: recovers (peak |theta| 0.162 rad)
v4       : recovers up to 9.75 N, diverges from 10.75 N;  at the demo kick: DIVERGES
canary   : diverges from 21.25 N;  at the demo kick: recovers (peak |theta| 0.268 rad)
range where ctrl_safe recovers and v4 diverges: [10.75, 24.25] N for 100 ms
  ... and the canary loop (v4 until the switch) also survives: [10.75, 21.00] N -> demo kick 16.0 N
  -16.0 N: ctrl_safe recovers, v4 DIVERGES
```

**Decision (please review):** the demo kick is the middle of the narrower range
[10.75, 21.00] N, not of [10.75, 24.25] N. In the demo v4 is in command when the kick
starts, and the supervisor's one-step prediction cannot see the external force, so v4
keeps commanding for the first ticks of the kick, until the state leaves E. Above
21 N those ticks are enough to make the pole fall even though `ctrl_safe` then takes
over ("canary" curve, authority rule only, no rollback). Under 21 N the full loop
survives. 16 N leaves about 5 N of margin on each side.

## Blame verdict at the demo kick (rules of section 4.5)

Simulated with the AI in command until the authority rule takes over:

```
v2 16.0 N: the state never leaves E (no switch, nothing to blame)
v4 16.0 N: tick 9: x left E (V=336) -> rule (c): AI rollout leaves R=True, ctrl_safe's=False -> GUILTY
```

So with v4 in probation the demo kick produces: authority to `ctrl_safe` at tick 9,
verdict (c) guilty, rollback to v2 (SUP-6). With v2 the same kick changes nothing.
