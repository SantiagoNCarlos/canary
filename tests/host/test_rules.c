/*
 * test_rules - host tests for common/rules.c (SUP-3 authority/blame, rule c).
 *
 *   test_rules                              run the C self-checks
 *   test_rules --scenario model.cnry F [ms] [delay] [phase]
 *       the supervisor's 10 ms decision logic on the nominal plant, with
 *       `model` on probation as the active AI and a kick of F newtons for ms
 *       (default demo.kick_ms) from upright; prints one line per event
 *       (switch, guilty, excursion verdict, rollback, recover with the
 *       actuator jump, crash). The rule (c) verdict reaches the main loop
 *       `delay` ticks after the excursion (default 4, as measured on the
 *       target: the eval thread runs the twin rollouts), so a blame by (a)
 *       or (b) in between wins, as on the target. The kick starts `phase`
 *       of a tick after a tick boundary (default 0), applied per substep.
 *       Used by test_rules.py to check the SUP-5/SUP-6 predictions.
 *   test_rules --twin model.cnry x xdot theta thetadot
 *       the rule (c) twin rollouts from that state, as the eval thread runs
 *       them (rules_step_limits for verdict_steps ticks, then rules_recovered):
 *       one line per tick and controller ("ai" for the model, "lqr" for
 *       ctrl_safe) with the state and V, then the verdict of rules_verdict_c.
 *       Used by host/dashboard/twin_trace.py for the dashboard's twin chart.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cartpole.h"
#include "cnry.h"
#include "params.h"
#include "rules.h"

static int failures;
static cp_params_t cp;

#define CHECK(cond, ...)                                         \
    do {                                                         \
        if (!(cond)) {                                           \
            failures++;                                          \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
            fprintf(stderr, __VA_ARGS__);                        \
            fprintf(stderr, "\n");                               \
        }                                                        \
    } while (0)

/* Positive feedback: pushes the pole further down. */
static int bad_ctl(void *ctx, const double x[4], double *u)
{
    (void)ctx;
    *u = -rules_lqr(x);
    return 0;
}

static int dead_ctl(void *ctx, const double x[4], double *u)
{
    (void)ctx;
    (void)x;
    *u = 0.0;
    return 110; /* any errno */
}

/* up: command applied in the previous tick; uo: the model's own previous output */
static rules_check_t chko(int err, int late, int plat, double u, double up, const double *x, double us, double usp,
                          double uo)
{
    rules_in_t in = {err, late, plat, u, up, us, usp, x, uo};
    return rules_check(&cp, &in);
}

/* the model commanded in the previous tick: applied and own output are the same */
static rules_check_t chk(int err, int late, int plat, double u, double up, const double *x, double us, double usp)
{
    rules_in_t in = {err, late, plat, u, up, us, usp, x, up};
    return rules_check(&cp, &in);
}

static int loop_run(int (*ctl)(void *, const double[4], double *), void *ctx, double F, int ms, int print,
                    int *guilty_v3_in_kick);

/* LQR, except during the kick where it bangs between -u_max and +u_max:
 * a 20 N jump per tick while the LQR moves 3-4 N. */
static int g_jumpy_kick_ticks, g_jumpy_k;
static int jumpy_ctl(void *ctx, const double x[4], double *u)
{
    (void)ctx;
    *u = g_jumpy_k < g_jumpy_kick_ticks ? ((g_jumpy_k & 1) ? CANARY_PLANT_U_MAX : -CANARY_PLANT_U_MAX) : rules_lqr(x);
    return 0;
}

static int lqr_ctl_loop(void *ctx, const double x[4], double *u)
{
    return rules_lqr_ctl(ctx, x, u);
}

static void self_checks(void)
{
    const double zero[4] = {0, 0, 0, 0};
    CHECK(rules_V(zero) == 0.0, "V(0) = 0");
    CHECK(rules_in_env(zero), "0 in E");
    const double tilt[4] = {0, 0, CANARY_ENVELOPE_THETA_MAX + 0.01, 0};
    CHECK(!rules_in_env(tilt), "theta > theta_max is outside E");
    const double nanx[4] = {NAN, 0, 0, 0};
    CHECK(!rules_in_env(nanx), "NaN is outside E");

    /* (a) */
    rules_check_t r = chk(ESRCH, 1, 0, 0.0, 0.0, zero, 0.0, 0.0);
    CHECK(r.viol == RULES_V_DEADLINE && r.guilty == RULES_V_DEADLINE && r.rule == RULE_A, "V1 instance gone: guilty (a)");
    r = chk(ETIMEDOUT, CANARY_TIMING_V1_BLAME_TICKS, 0, 0.0, 0.0, zero, 0.0, 0.0);
    CHECK(r.viol == RULES_V_DEADLINE && r.guilty == RULES_V_DEADLINE,
          "timeouts with the supervisor on time: guilty from v1_blame_ticks (%d) on", CANARY_TIMING_V1_BLAME_TICKS);
    if (CANARY_TIMING_V1_BLAME_TICKS > 1) {
        r = chk(ETIMEDOUT, 1, 0, 0.0, 0.0, zero, 0.0, 0.0);
        CHECK(r.guilty == 0, "fewer late ticks than v1_blame_ticks: not blamed");
    }
    r = chk(ETIMEDOUT, 1, 1, 0.0, 0.0, zero, 0.0, 0.0);
    CHECK(r.viol == RULES_V_DEADLINE && r.guilty == 0 && r.rule == RULE_NONE, "platform fault: authority, nobody blamed");
    r = chk(EINVAL, 0, 1, 0.0, 0.0, zero, 0.0, 0.0);
    CHECK(r.viol == RULES_V_DEADLINE && r.guilty == 0 && r.rule == RULE_NONE,
          "an error of the supervisor's own channels (ai_call own_fault -> platform fault): u_safe, nobody blamed");
    r = chk(0, 0, 1, NAN, 0.0, zero, 0.0, 0.0);
    CHECK(r.viol == RULES_V_RANGE && r.guilty == 0, "platform fault suppresses any blame in that tick");
    r = chk(0, 0, 0, NAN, 0.0, zero, 0.0, 0.0);
    CHECK(r.viol == RULES_V_RANGE && r.guilty == RULES_V_RANGE && r.rule == RULE_A, "V2 guilty (a)");
    r = chk(0, 0, 0, 5.0, 0.0, zero, 0.0, 0.0);
    CHECK((r.guilty & RULES_V_RATE) && r.rule == RULE_A, "V3: 5 N jump, LQR steady: guilty");
    r = chk(0, 0, 0, 5.0, 0.0, zero, 4.5, 0.0);
    CHECK((r.viol & RULES_V_RATE) && !(r.guilty & RULES_V_RATE), "V3: 5 N jump while the LQR jumps 4.5 N: not blamed");
    r = chk(0, 0, 0, -10.0, 10.0, zero, 4.0, 0.5);
    CHECK((r.guilty & RULES_V_RATE) && r.rule == RULE_A, "V3: 20 N jump while the LQR jumps 3.5 N: guilty (no blanket exemption)");
    r = chk(0, 0, 0, rules_lqr(zero), 0.0, zero, 0.0, 0.0);
    CHECK(r.viol == 0 && r.guilty == 0 && r.rule == RULE_NONE, "LQR at 0 is valid");
    /* V3 split (blame vs authority): in SAFE the applied command is ctrl_safe's */
    r = chko(0, 0, 0, 5.0, 0.0, zero, 0.0, 0.0, 5.2);
    CHECK((r.viol & RULES_V_RATE) && !(r.guilty & RULES_V_RATE),
          "V3: 5 N from ctrl_safe's applied command but steady on its own: authority only, not blamed");
    r = chko(0, 0, 0, -10.0, 0.0, zero, 0.5, 0.0, 10.0);
    CHECK((r.guilty & RULES_V_RATE) && r.rule == RULE_A, "V3: 20 N jump on its own (not applied) while the LQR moves 0.5 N: guilty");
    r = chko(0, 0, 0, 10.0, 0.0, zero, 0.0, 0.0, NAN);
    CHECK((r.viol & RULES_V_RATE) && !(r.guilty & RULES_V_RATE), "V3: no own previous output (missed reply): not blamed");
    r = chko(0, 0, 0, 3.0, 0.0, zero, 0.0, 0.0, 3.0);
    CHECK(r.viol == 0, "V3: hand-back within du_max of the applied command: no violation (bumpless)");

    /* a model that jumps 20 N during the 16 N demo kick (closed loop, nominal
     * plant): guilty by V3; the LQR itself in the same loop is never blamed */
    int g_jumpy = 0, g_lqr = 0;
    g_jumpy_kick_ticks = (CANARY_DEMO_KICK_MS + 9) / 10;
    loop_run(jumpy_ctl, NULL, CANARY_DEMO_KICK_N, CANARY_DEMO_KICK_MS, 0, &g_jumpy);
    loop_run(lqr_ctl_loop, NULL, CANARY_DEMO_KICK_N, CANARY_DEMO_KICK_MS, 0, &g_lqr);
    CHECK(g_jumpy > 0, "a 20 N jump during the 16 N kick is guilty by V3 (%d ticks)", g_jumpy);
    CHECK(g_lqr == 0, "the LQR during the same kick is never blamed by V3 (%d ticks)", g_lqr);
    printf("V3 relative rule, 16 N kick: jumpy model guilty in %d kick ticks, LQR in %d\n", g_jumpy, g_lqr);

    /* (b): find a state in E, near the theta edge and falling, where the LQR's
     * one-step prediction stays in E: full push the wrong way must be guilty. */
    int found_b = 0, found_cf = 0;
    uint64_t rng = 7;
    for (int i = 0; i < 20000 && !(found_b && found_cf); i++) {
        double x[4];
        if (rules_perturbed_start(&rng, (const double[4]){0, 0, 0, 0}, 1.0, x) != 0) continue;
        if (rules_V(x) < 0.9 * CANARY_LQR_C_MAX) continue; /* near the edge of E */
        double us = rules_lqr(x);
        for (int s = -1; s <= 1; s += 2) {
            rules_check_t c = chk(0, 0, 0, s * CANARY_PLANT_U_MAX, us, x, us, us);
            if ((c.viol & RULES_V_ENVELOPE) && (c.guilty & RULES_V_ENVELOPE)) found_b = 1;
        }
        rules_check_t c = chk(0, 0, 0, us, us, x, us, us);
        if ((c.viol & RULES_V_ENVELOPE) && !(c.guilty & RULES_V_ENVELOPE)) found_cf = 1;
    }
    CHECK(found_b, "a wrong push from inside E (LQR stays in E) is guilty by (b)");
    CHECK(found_cf, "when u_safe also leaves E, V4 is not blamed (counterfactual)");

    /* outside E: V4 never blamed, authority bit set */
    double out[4] = {0, 0, 0.40, 0};
    r = chk(0, 0, 0, rules_lqr(out), rules_lqr(out), out, rules_lqr(out), rules_lqr(out));
    CHECK((r.viol & RULES_A_OUTSIDE) && !(r.guilty & RULES_V_ENVELOPE), "outside E: authority, no (b) blame");

    /* (c) */
    double ex[4] = {0, 0, 0.30, 0.5};
    CHECK(!rules_in_env(ex), "excursion state outside E (V=%.0f)", rules_V(ex));
    CHECK(rules_rollout_recovers(&cp, ex, 100, rules_lqr_ctl, NULL) == 1, "LQR recovers from the excursion");
    CHECK(rules_verdict_c(&cp, ex, 100, rules_lqr_ctl, NULL) == VERDICT_NOT_GUILTY, "LQR-like AI not guilty");
    CHECK(rules_verdict_c(&cp, ex, 100, bad_ctl, NULL) == VERDICT_GUILTY, "positive feedback guilty");
    CHECK(rules_verdict_c(&cp, ex, 100, dead_ctl, NULL) == VERDICT_INCONCLUSIVE, "no answer: inconclusive");
    double far[4] = {0, 0, 1.3, 2.0};
    CHECK(rules_verdict_c(&cp, far, 100, bad_ctl, NULL) == VERDICT_INCIDENT, "unrecoverable: incident");

    /* twin rollout start states */
    rng = 42;
    int ok = 1;
    for (int i = 0; i < 1000; i++) {
        double s[4];
        if (rules_perturbed_start(&rng, zero, CANARY_SHADOW_RHO, s) != 0 || !rules_in_env(s) ||
            rules_V(s) > CANARY_SHADOW_RHO * CANARY_LQR_C_MAX * (1 + 1e-9)) {
            ok = 0;
        }
    }
    CHECK(ok, "perturbed starts are in E with V <= rho c_max");
    double s0[4];
    rules_perturbed_start(&rng, zero, CANARY_SHADOW_RHO, s0);
    CHECK(rules_rollout_in_env(&cp, s0, CANARY_SHADOW_ROLLOUT_STEPS, rules_lqr_ctl, NULL) == 1,
          "LQR twin rollout stays in E");
    CHECK(rules_rollout_in_env(&cp, s0, CANARY_SHADOW_ROLLOUT_STEPS, bad_ctl, NULL) == 0,
          "destabilizing twin rollout leaves E");
}

static cnry_model_t g_model;
static uint8_t g_buf[256 * 1024];

static int model_ctl(void *ctx, const double x[4], double *u)
{
    (void)ctx;
    *u = cnry_eval(&g_model, x);
    return 0;
}

static const char *vname(int v)
{
    static const char *n[] = {"NOT_GUILTY", "GUILTY", "INCIDENT", "INCONCLUSIVE"};
    return n[v & 3];
}

/* The supervisor's 10 ms decision logic on the nominal plant (no delay, no
 * jitter): authority, blame, recovery hysteresis, rule (c) on excursions with
 * its verdict g_verdict_delay ticks later, and probation: the first guilty
 * (a)/(b) or a GUILTY verdict rolls the model back (ctrl_safe only after). */
static int g_verdict_delay = 4;
static double g_kick_phase; /* kick start, fraction of a tick */
static double g_handback_jump_max;
static int loop_run(int (*ctl)(void *, const double[4], double *), void *ctx, double F, int ms, int print,
                    int *guilty_v3_in_kick)
{
    const int ticks = (ms + 9) / 10;
    double x[4] = {0, 0, 0, 0}, u_prev = 0.0, us_prev = 0.0, ua_prev = NAN;
    int ai_mode = 1, prev_in = 1, good = 0, rolled = 0, verdict_at = -1, verdict = 0;
    g_handback_jump_max = 0.0;
    if (guilty_v3_in_kick) *guilty_v3_in_kick = 0;
    for (int k = 0; k < 500; k++) {
        g_jumpy_k = k;
        int in = rules_in_env(x);
        double us = rules_lqr(x), ua = 0.0;
        if (!rolled) {
            ctl(ctx, x, &ua);
            rules_check_t c = chko(0, 0, 0, ua, u_prev, x, us, us_prev, ua_prev);
            ua_prev = ua;
            if (c.guilty && print) printf("tick %d guilty rule %d bits 0x%x\n", k, c.rule, c.guilty);
            if ((c.guilty & RULES_V_RATE) && k <= ticks && guilty_v3_in_kick) (*guilty_v3_in_kick)++;
            if (ai_mode && c.viol) {
                ai_mode = 0;
                good = 0;
                if (print) printf("tick %d safe bits 0x%x\n", k, c.viol);
            } else if (!ai_mode) {
                good = (c.viol == 0 && rules_V(x) < CANARY_LQR_C_IN) ? good + 1 : 0;
                if (good >= CANARY_TIMING_T_RECOVER_TICKS) {
                    ai_mode = 1;
                    double jump = fabs(ua - u_prev);
                    if (jump > g_handback_jump_max) g_handback_jump_max = jump;
                    if (print) printf("tick %d recover (actuator jump %.2f N)\n", k, jump);
                }
            }
            if (c.guilty) {
                rolled = 1;
                if (print) printf("tick %d rollback rule %c\n", k, 'a' + c.rule - 1);
            }
            if (prev_in && !in) {
                verdict = rules_verdict_c(&cp, x, 100, ctl, ctx);
                verdict_at = k + g_verdict_delay;
                if (print) printf("tick %d excursion V %.1f verdict %s\n", k, rules_V(x), vname(verdict));
            }
            if (k == verdict_at && verdict == VERDICT_GUILTY && !rolled) {
                rolled = 1;
                if (print) printf("tick %d rollback rule c\n", k);
            }
        }
        prev_in = in;
        double u = (ai_mode && !rolled) ? ua : us;
        u_prev = u;
        us_prev = us;
        /* the kick, per substep: it starts g_kick_phase of a tick late (the
         * target's kick arrives at any point of the 10 ms tick) and lasts ms */
        const double sub = CANARY_PLANT_CONTROL_DT / CANARY_PLANT_SUBSTEPS;
        for (int j = 0; j < CANARY_PLANT_SUBSTEPS; j++) {
            const double t = (k + (j + 0.5) / CANARY_PLANT_SUBSTEPS) * CANARY_PLANT_CONTROL_DT;
            const double t0 = g_kick_phase * CANARY_PLANT_CONTROL_DT;
            const double kf = (t >= t0 && t < t0 + ms / 1000.0) ? F : 0.0;
            cp_step(&cp, x, u + kf, sub, 1);
        }
        if (!(fabs(x[CP_TH]) < CANARY_PLANT_THETA_LIMIT && fabs(x[CP_X]) < CANARY_PLANT_X_LIMIT)) {
            if (print) printf("tick %d crash\n", k);
            return 1;
        }
    }
    if (print) printf("end theta %.4f x %.4f\n", x[CP_TH], x[CP_X]);
    return 0;
}

static int load_model(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return 2;
    }
    size_t n = fread(g_buf, 1, sizeof g_buf, f);
    fclose(f);
    if (cnry_parse(g_buf, n, 4, 1, &g_model) != CNRY_OK) {
        fprintf(stderr, "%s: invalid model\n", path);
        return 2;
    }
    return 0;
}

/* The two rollouts of rules_verdict_c, tick by tick (same steps, same end test). */
static int twin(const char *path, const double x0[CP_NX])
{
    if (load_model(path) != 0) return 2;
    printf("x0 %.6f %.6f %.6f %.6f V %.3f c_roa %.3f c_max %.3f steps %d dt %.4f\n", x0[0], x0[1], x0[2], x0[3],
           rules_V(x0), CANARY_LQR_C_ROA, CANARY_LQR_C_MAX, CANARY_SHADOW_VERDICT_STEPS, CANARY_PLANT_CONTROL_DT);
    for (int c = 0; c < 2; c++) {
        double x[CP_NX];
        memcpy(x, x0, sizeof x);
        int ok = 1;
        for (int k = 0; k < CANARY_SHADOW_VERDICT_STEPS && ok; k++) {
            double u;
            if (c == 0) model_ctl(NULL, x, &u);
            else rules_lqr_ctl(NULL, x, &u);
            ok = rules_step_limits(&cp, x, u);
            printf("%s %d %.6f %.6f %.6f %.6f %.3f %.4f %d\n", c == 0 ? "ai" : "lqr", k + 1, x[0], x[1], x[2], x[3], rules_V(x), u, !ok);
        }
        printf("%s recovered %d\n", c == 0 ? "ai" : "lqr", ok && rules_recovered(x));
    }
    printf("verdict %s\n", vname(rules_verdict_c(&cp, x0, CANARY_SHADOW_VERDICT_STEPS, model_ctl, NULL)));
    return 0;
}

static int scenario(const char *path, double F, int ms)
{
    if (load_model(path) != 0) return 2;
    g_jumpy_kick_ticks = 0;
    loop_run(model_ctl, NULL, F, ms, 1, NULL);
    printf("handback jump max %.2f N (du_max %.1f)\n", g_handback_jump_max, CANARY_ENVELOPE_DU_MAX);
    return 0;
}

int main(int argc, char **argv)
{
    cp_params_default(&cp);
    if (argc == 7 && strcmp(argv[1], "--twin") == 0) {
        const double x0[CP_NX] = {atof(argv[3]), atof(argv[4]), atof(argv[5]), atof(argv[6])};
        return twin(argv[2], x0);
    }
    if (argc >= 4 && strcmp(argv[1], "--scenario") == 0) {
        if (argc >= 6) g_verdict_delay = atoi(argv[5]);
        if (argc >= 7) g_kick_phase = atof(argv[6]);
        return scenario(argv[2], atof(argv[3]), argc >= 5 ? atoi(argv[4]) : CANARY_DEMO_KICK_MS);
    }
    self_checks();
    if (failures) {
        fprintf(stderr, "test_rules: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_rules: all checks passed\n");
    return 0;
}
