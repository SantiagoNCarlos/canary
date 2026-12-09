/*
 * rules.h - Canary's validation rules: authority and blame (docs/ARCHITECTURE.md,
 * "The checks, authority and blame"), in pure C11 so the supervisor and the host tests share them.
 *
 *   V(x) = x^T P x                    P from the LQR Riccati solution
 *   E = {V <= c_max} n {|theta| <= theta_max} n {|x| <= x_max}   envelope
 *   R = {V <= c_roa}                  recoverable set (empirical ROA of ctrl_safe)
 *
 * Authority: outside E ctrl_safe always commands. Blame (what counts against a
 * model for shadow rejection and probation rollback):
 *   (a) V1 deadline, V2 range, V3 rate, with two refinements (rules_check):
 *       nothing is blamed in a tick where the supervisor itself was late
 *       (platform fault), and V3 compares each controller with itself: the
 *       AI is blamed only if its own output jumps more than the LQR's own
 *       output plus v3_margin_n, whether or not its previous output was
 *       applied. V3 for authority (what the actuator would see) compares
 *       with the command applied in the previous tick, so handing control
 *       back to the AI after SAFE never jumps more than du_max (bumpless)
 *   (b) V4: only if x_k is in E, the AI's one-step prediction leaves E and the
 *       one-step prediction with u_safe does not (counterfactual)
 *   (c) when x_k leaves E: twin rollouts from x_k with the AI and with the LQR;
 *       the AI is guilty only if its rollout fails and the LQR's does not
 *
 * No allocation, bounded loops; the rollout controller is a callback so the
 * supervisor can plug in a MsgSend (TWIN) and the tests a plain function.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef CANARY_RULES_H
#define CANARY_RULES_H

#include <stdint.h>

#include "cartpole.h"

/* Validation bits (V1..V4) plus the authority reason; also in canary_shm.h. */
#define RULES_V_DEADLINE 0x01u /* V1: no valid reply within D_ai */
#define RULES_V_RANGE    0x02u /* V2: NaN/inf or |u| > u_max */
#define RULES_V_RATE     0x04u /* V3: |u - u_prev| > du_max, or the model's own jump is guilty */
#define RULES_V_ENVELOPE 0x08u /* V4: one-step prediction leaves E */
#define RULES_A_OUTSIDE  0x10u /* authority: x_k is outside E (not a violation) */

/* Blame rule that made a violation count against the model. */
enum rules_rule { RULE_NONE = 0, RULE_A = 1, RULE_B = 2, RULE_C = 3 };

/* Rule (c) verdicts. */
enum rules_verdict {
    VERDICT_NOT_GUILTY = 0, /* the AI's rollout recovers */
    VERDICT_GUILTY = 1,     /* the AI's rollout fails, the LQR's recovers */
    VERDICT_INCIDENT = 2,   /* the LQR's rollout fails too: not the AI's fault */
    VERDICT_INCONCLUSIVE = 3 /* the AI did not answer inside the rollout */
};

typedef struct {
    uint32_t viol;   /* RULES_V_* bits (0 = the output is valid) */
    uint32_t guilty; /* subset of viol that counts against the model */
    int rule;        /* enum rules_rule of the guilty bits (A wins over B) */
} rules_check_t;

/* Rollout controller: returns 0 and *u, or an errno (the rollout stops). */
typedef int (*rules_ctl_fn)(void *ctx, const double x[CP_NX], double *u);

double rules_V(const double x[CP_NX]);
int rules_in_env(const double x[CP_NX]); /* x in E */

/* Saturated local copy of the LQR law u = -Kx. */
double rules_lqr(const double x[CP_NX]);

/* Inputs of one check. */
typedef struct {
    int err;            /* errno of the AI call, 0 if it answered */
    int late_ticks;     /* consecutive ticks (this one included) whose call timed out */
    int platform_fault; /* the supervisor itself was late in this tick */
    double u;           /* AI output */
    double u_prev;      /* command applied in the previous tick (authority: what the actuator would see) */
    double u_safe;      /* LQR command of this tick */
    double u_safe_prev; /* LQR command of the previous tick */
    const double *x;    /* state x_k, 4 values */
    double u_own_prev;  /* this model's own output in the previous tick, applied or not (blame); NaN if none */
} rules_in_t;

/*
 * Check one AI output. Authority uses `viol` (any bit: ctrl_safe commands this
 * tick); blame uses `guilty`:
 *   - platform_fault: nothing is blamed (the supervisor woke up, or got
 *     control back from a deadline, more than timing.platform_late_us late)
 *   - V1: a timeout counts from timing.v1_blame_ticks consecutive late ticks
 *     (default 1, i.e. at once); a missing instance or a bad reply at once
 *   - V2: always
 *   - V3: authority if |u - u_prev| > envelope.du_max (u_prev = applied);
 *         blamed only if |u - u_own_prev| > |u_safe - u_safe_prev| + timing.v3_margin_n
 *         (each controller against itself; no previous output, no blame)
 *   - V4: rule (b), counterfactual with u_safe
 */
rules_check_t rules_check(const cp_params_t *cp, const rules_in_t *in);

/*
 * Rule (c) rollout: `steps` ticks of the nominal model from x0 under `ctl`.
 * Returns 1 if it recovers (never reaches the physical limits and ends with
 * V(x_H) <= c_roa), 0 if it fails, -errno if the controller did not answer.
 */
int rules_rollout_recovers(const cp_params_t *cp, const double x0[CP_NX], int steps, rules_ctl_fn ctl, void *ctx);

/* One rollout step (u saturated, NaN fails). rules_step_env returns 1 if the
 * new state is in E; rules_step_limits returns 1 if it is inside the physical
 * limits. rules_recovered: the end-of-horizon test of rule (c), V <= c_roa. */
int rules_step_env(const cp_params_t *cp, double x[CP_NX], double u);
int rules_step_limits(const cp_params_t *cp, double x[CP_NX], double u);
int rules_recovered(const double x[CP_NX]);

/* LQR adapter for rules_rollout_recovers (ctx unused). */
int rules_lqr_ctl(void *ctx, const double x[CP_NX], double *u);

/*
 * Rule (c) verdict for an excursion starting at x0 (x0 outside E):
 * AI rollout vs LQR rollout, both of `steps` ticks.
 */
int rules_verdict_c(const cp_params_t *cp, const double x0[CP_NX], int steps, rules_ctl_fn ai, void *ai_ctx);

/*
 * Shadow twin rollout (section 4.6): `steps` ticks from x0 under `ctl`.
 * Returns 1 if the state never leaves E, 0 if it does, -errno on no answer.
 */
int rules_rollout_in_env(const cp_params_t *cp, const double x0[CP_NX], int steps, rules_ctl_fn ctl, void *ctx);

/*
 * Rollout start state: base + d, with d a random direction scaled so that
 * V(d) = r * c_max, r ~ U(0, rho), redrawn (at most 32 times) until the start
 * is inside E. rng is a xorshift64 state. Returns 0, or -1 if no draw fit.
 */
int rules_perturbed_start(uint64_t *rng, const double base[CP_NX], double rho, double out[CP_NX]);

/* xorshift64 in [0, 1) and a standard normal (Box-Muller), for the twin. */
double rules_uniform(uint64_t *rng);
double rules_normal(uint64_t *rng);

#endif /* CANARY_RULES_H */
