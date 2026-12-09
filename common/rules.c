/*
 * rules.c - authority and blame rules (section 4.5), see rules.h.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include "rules.h"

#include <errno.h>
#include <math.h>
#include <string.h>

#include "params.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const double K[CP_NX] = CANARY_LQR_K;
static const double P[CP_NX][CP_NX] = CANARY_LQR_P;

double rules_V(const double x[CP_NX])
{
    double v = 0.0;
    for (int i = 0; i < CP_NX; i++)
        for (int j = 0; j < CP_NX; j++) v += x[i] * P[i][j] * x[j];
    return v;
}

int rules_in_env(const double x[CP_NX])
{
    /* written so that NaN is outside */
    return rules_V(x) <= CANARY_LQR_C_MAX && fabs(x[CP_TH]) <= CANARY_ENVELOPE_THETA_MAX &&
           fabs(x[CP_X]) <= CANARY_ENVELOPE_X_MAX;
}

static double clamp_u(double u)
{
    if (u > CANARY_PLANT_U_MAX) return CANARY_PLANT_U_MAX;
    if (u < -CANARY_PLANT_U_MAX) return -CANARY_PLANT_U_MAX;
    return u;
}

double rules_lqr(const double x[CP_NX])
{
    double u = 0.0;
    for (int i = 0; i < CP_NX; i++) u -= K[i] * x[i];
    return clamp_u(u);
}

int rules_lqr_ctl(void *ctx, const double x[CP_NX], double *u)
{
    (void)ctx;
    *u = rules_lqr(x);
    return 0;
}

static int predict_in_env(const cp_params_t *cp, const double x[CP_NX], double u)
{
    double xh[CP_NX];
    memcpy(xh, x, sizeof xh);
    cp_step(cp, xh, u, CANARY_PLANT_CONTROL_DT, CANARY_PLANT_SUBSTEPS);
    return rules_in_env(xh);
}

rules_check_t rules_check(const cp_params_t *cp, const rules_in_t *in)
{
    rules_check_t r = {0, 0, RULE_NONE};
    const double u = in->u, *x = in->x;
    if (in->err != 0) {
        r.viol = RULES_V_DEADLINE;
        if (in->err != ETIMEDOUT || in->late_ticks >= CANARY_TIMING_V1_BLAME_TICKS) {
            r.guilty = RULES_V_DEADLINE;
            r.rule = RULE_A;
        }
    } else if (!isfinite(u) || fabs(u) > CANARY_PLANT_U_MAX) {
        r.viol = r.guilty = RULES_V_RANGE;
        r.rule = RULE_A;
    } else {
        /* authority: the actuator must not jump more than du_max from the
         * command applied in the previous tick (also when control goes back
         * to the AI after SAFE: bumpless transfer) */
        if (fabs(u - in->u_prev) > CANARY_ENVELOPE_DU_MAX) r.viol |= RULES_V_RATE;
        /* blame: the AI against its own previous output, the LQR against its
         * own. During a kick the LQR itself moves 3-4 N per tick; the AI is
         * guilty only if it jumps clearly more than that. Comparing with the
         * applied command instead blamed a good-but-different model in the
         * tick after a switch to SAFE, for not matching ctrl_safe's command. */
        if (isfinite(in->u_own_prev) &&
            fabs(u - in->u_own_prev) > fabs(in->u_safe - in->u_safe_prev) + CANARY_TIMING_V3_MARGIN_N) {
            r.viol |= RULES_V_RATE;
            r.guilty |= RULES_V_RATE;
            r.rule = RULE_A;
        }
        int in_env = rules_in_env(x);
        if (!predict_in_env(cp, x, u)) {
            r.viol |= RULES_V_ENVELOPE;
            /* (b): only from inside E, and only if u_safe would have stayed in E */
            if (in_env && predict_in_env(cp, x, in->u_safe)) {
                r.guilty |= RULES_V_ENVELOPE;
                if (r.rule == RULE_NONE) r.rule = RULE_B;
            }
        }
        if (!in_env) r.viol |= RULES_A_OUTSIDE;
    }
    if (in->platform_fault) {
        /* the platform, not the model: authority as usual, nobody blamed */
        r.guilty = 0;
        r.rule = RULE_NONE;
    }
    return r;
}

static int at_limits(const double x[CP_NX])
{
    return !(fabs(x[CP_TH]) < CANARY_PLANT_THETA_LIMIT && fabs(x[CP_X]) < CANARY_PLANT_X_LIMIT);
}

int rules_step_env(const cp_params_t *cp, double x[CP_NX], double u)
{
    if (!isfinite(u)) return 0;
    cp_step(cp, x, clamp_u(u), CANARY_PLANT_CONTROL_DT, CANARY_PLANT_SUBSTEPS);
    return rules_in_env(x);
}

int rules_step_limits(const cp_params_t *cp, double x[CP_NX], double u)
{
    if (!isfinite(u)) return 0;
    cp_step(cp, x, clamp_u(u), CANARY_PLANT_CONTROL_DT, CANARY_PLANT_SUBSTEPS);
    return !at_limits(x);
}

int rules_recovered(const double x[CP_NX])
{
    return rules_V(x) <= CANARY_LQR_C_ROA;
}

int rules_rollout_recovers(const cp_params_t *cp, const double x0[CP_NX], int steps, rules_ctl_fn ctl, void *ctx)
{
    double x[CP_NX];
    memcpy(x, x0, sizeof x);
    for (int k = 0; k < steps; k++) {
        double u;
        int e = ctl(ctx, x, &u);
        if (e != 0) return -e;
        if (!rules_step_limits(cp, x, u)) return 0;
    }
    return rules_recovered(x);
}

int rules_verdict_c(const cp_params_t *cp, const double x0[CP_NX], int steps, rules_ctl_fn ai, void *ai_ctx)
{
    int a = rules_rollout_recovers(cp, x0, steps, ai, ai_ctx);
    if (a < 0) return VERDICT_INCONCLUSIVE;
    int s = rules_rollout_recovers(cp, x0, steps, rules_lqr_ctl, NULL);
    if (!s) return VERDICT_INCIDENT;
    return a ? VERDICT_NOT_GUILTY : VERDICT_GUILTY;
}

int rules_rollout_in_env(const cp_params_t *cp, const double x0[CP_NX], int steps, rules_ctl_fn ctl, void *ctx)
{
    double x[CP_NX];
    memcpy(x, x0, sizeof x);
    for (int k = 0; k < steps; k++) {
        double u;
        int e = ctl(ctx, x, &u);
        if (e != 0) return -e;
        if (!rules_step_env(cp, x, u)) return 0;
    }
    return 1;
}

double rules_uniform(uint64_t *rng)
{
    uint64_t s = *rng ? *rng : 0x9e3779b97f4a7c15ULL;
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    *rng = s;
    return (double)(s >> 11) * (1.0 / 9007199254740992.0);
}

double rules_normal(uint64_t *rng)
{
    double u1 = rules_uniform(rng), u2 = rules_uniform(rng);
    if (u1 < 1e-300) u1 = 1e-300;
    return sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
}

int rules_perturbed_start(uint64_t *rng, const double base[CP_NX], double rho, double out[CP_NX])
{
    for (int tries = 0; tries < 32; tries++) {
        double d[CP_NX];
        for (int i = 0; i < CP_NX; i++) d[i] = rules_normal(rng);
        double vd = rules_V(d);
        if (!(vd > 0.0)) continue;
        double s = sqrt(rules_uniform(rng) * rho * CANARY_LQR_C_MAX / vd);
        for (int i = 0; i < CP_NX; i++) out[i] = base[i] + s * d[i];
        if (rules_in_env(out)) return 0;
    }
    return -1;
}
