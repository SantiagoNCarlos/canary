/*
 * supervisor - Canary's decision module, main loop (SUP-1, SUP-2).
 *
 * Every 10 ms (pulse timer, SCHED_FIFO 55), following section 4.4 of the brief:
 *   1. wait for the timer pulse
 *   2. read the plant state from shm (bounded seqlock read)
 *   3. ask ctrl_safe for u_safe            (MsgSend + TimerTimeout, D_safe)
 *   4. if an AI is active, ask it for u_ai  (MsgSend + TimerTimeout, D_ai)
 *   5. accept u_ai only if it passes V1-V4 (deadline, range, rate, one-step
 *      envelope); otherwise apply u_safe IN THE SAME TICK and switch to SAFE
 *   6. send u_applied to actuator_drv       (MsgSend + TimerTimeout, D_act)
 *   7. (black box: BB-1, not yet)
 *   8. publish metrics in shm (/canary_sup)
 *
 * Errors handled on every call: ETIMEDOUT (deadline), ESRCH / EBADF (server
 * gone: the connection is dropped and re-opened later).
 *
 * AI outputs are validated with rules V1-V4 (SUP-3). In SAFE mode the AI gets
 * control back only after T_recover ticks of valid outputs with V(x) < c_in
 * (SUP-4). Not yet here: shadow evaluation and model lifecycle (SUP-5, SUP-6).
 *
 * Usage: supervisor [-a <ai-version>]     e.g. -a v2  -> canary/ai/v2
 *
 * Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "canary_msg.h"
#include "canary_shm.h"
#include "cartpole.h"
#include "ipc.h"
#include "log.h"
#include "params.h"
#include "rt.h"

#define TICK_PULSE (_PULSE_CODE_MINAVAIL + 1)
#define RECOVER_TICKS CANARY_TIMING_T_RECOVER_TICKS /* T_recover */
#define REOPEN_INTERVAL_TICKS 100  /* retry a lost connection once per second */

static const double K[4] = CANARY_LQR_K;
static const double P[4][4] = CANARY_LQR_P;
static cp_params_t g_cp;

/* Lyapunov-like value V(x) = x^T P x, P from the LQR Riccati solution. */
static double lyap(const double x[4])
{
    double v = 0.0;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) v += x[i] * P[i][j] * x[j];
    return v;
}

/*
 * Section 4.5 validation of an AI output for state x. Returns CANARY_V_* bits
 * (0 = valid). V4 predicts x_{k+1} = f(x_k, u) with the shared cart-pole model
 * (common/cartpole.c, the same code plant_sim runs): bounded, no allocation.
 */
static uint32_t validate(int err, double u, double u_prev, const double x[4])
{
    if (err != 0) return CANARY_V_DEADLINE;
    if (!isfinite(u) || fabs(u) > CANARY_PLANT_U_MAX) return CANARY_V_RANGE;
    uint32_t v = 0;
    if (fabs(u - u_prev) > CANARY_ENVELOPE_DU_MAX) v |= CANARY_V_RATE;
    double xh[4];
    memcpy(xh, x, sizeof xh);
    cp_step(&g_cp, xh, u, CANARY_PLANT_CONTROL_DT, CANARY_PLANT_SUBSTEPS);
    if (lyap(xh) > CANARY_LQR_C_MAX || fabs(xh[CP_TH]) > CANARY_ENVELOPE_THETA_MAX ||
        fabs(xh[CP_X]) > CANARY_ENVELOPE_X_MAX) {
        v |= CANARY_V_ENVELOPE;
    }
    return v;
}

typedef struct {
    const char *name;
    int coid;
    uint64_t last_try_tick;
} link_t;

typedef struct {
    link_t safe, act, ai;
    int have_ai;
    const canary_shm_t *plant_shm;
    canary_shm_t *shm;
    canary_sup_metrics_t m; /* private copy, published every tick */
    canary_plant_state_t st;
    uint32_t seq;
    uint32_t good_ai;
    uint64_t prev_wake;
    double u_prev;
} sup_t;

static double clamp_u(double u)
{
    if (u > CANARY_PLANT_U_MAX) return CANARY_PLANT_U_MAX;
    if (u < -CANARY_PLANT_U_MAX) return -CANARY_PLANT_U_MAX;
    return u;
}

/* Local copy of the LQR law: last line of defense if ctrl_safe itself fails. */
static double local_lqr(const double x[4])
{
    double u = 0.0;
    for (int i = 0; i < 4; i++) u -= K[i] * x[i];
    return clamp_u(u);
}

/* Re-open a lost connection, at most once per REOPEN_INTERVAL_TICKS. This is
 * only on the failure path; SUP-8 moves it out of the 10 ms thread. */
static void link_maybe_open(link_t *l, uint64_t tick)
{
    if (l->coid != -1) return;
    if (l->last_try_tick != 0 && tick - l->last_try_tick < REOPEN_INTERVAL_TICKS) return;
    l->last_try_tick = tick ? tick : 1;
    l->coid = name_open(l->name, 0);
    if (l->coid != -1) LOGI("supervisor: connected to %s", l->name);
}

static void link_fail(link_t *l, int err)
{
    if ((err == ESRCH || err == EBADF) && l->coid != -1) {
        name_close(l->coid);
        l->coid = -1;
        LOGW("supervisor: lost %s (errno %d)", l->name, err);
    }
}

/* One request/reply with a deadline. Returns 0 and *u on success, else errno. */
static int ask(link_t *l, const canary_ctrl_req_t *req, uint64_t deadline_ns, double *u, uint64_t *rtt)
{
    if (l->coid == -1) return ENOTCONN;
    canary_ctrl_rep_t rep;
    uint64_t t0 = rt_now_ns();
    long r = ipc_send_deadline(l->coid, req, sizeof *req, &rep, sizeof rep, deadline_ns);
    *rtt = rt_now_ns() - t0;
    if (r == -1) {
        int e = errno;
        link_fail(l, e);
        return e;
    }
    if (rep.seq != req->seq || rep.status != 0) return EBADMSG;
    *u = rep.u;
    return 0;
}

static void on_tick(sup_t *s)
{
    canary_sup_metrics_t *m = &s->m;
    const uint64_t wake = rt_now_ns();
    uint64_t rtt;

    /* period statistics */
    if (s->prev_wake != 0) {
        uint64_t period = wake - s->prev_wake;
        if (m->period_n == 0 || period < m->period_min_ns) m->period_min_ns = period;
        if (period > m->period_max_ns) m->period_max_ns = period;
        m->period_sum_ns += period;
        m->period_n++;
        if (period > CANARY_TIMING_PERIOD_NS + CANARY_TIMING_PERIOD_NS / 2) m->overrun_ticks++;
    }
    s->prev_wake = wake;

    link_maybe_open(&s->safe, m->tick);
    link_maybe_open(&s->act, m->tick);
    if (s->have_ai) link_maybe_open(&s->ai, m->tick);

    /* 2. state */
    if (s->plant_shm == NULL) {
        s->plant_shm = ipc_shm_open_ro(CANARY_SHM_PLANT);
    }
    if (s->plant_shm == NULL || canary_seq_read(s->plant_shm, &s->st, sizeof s->st, 8) != 0) {
        m->stale_state++;
    }

    canary_ctrl_req_t req;
    req.type = CANARY_MSG_CTRL_REQ;
    req.flags = 0;
    req.seq = ++s->seq;
    memcpy(req.x, s->st.x, sizeof req.x);

    /* 3. safe controller */
    double u_safe;
    int e = ask(&s->safe, &req, CANARY_TIMING_D_SAFE_NS, &u_safe, &rtt);
    if (e == 0) {
        if (rtt > m->safe_rtt_max_ns) m->safe_rtt_max_ns = rtt;
        u_safe = clamp_u(u_safe);
    } else {
        m->miss_safe++;
        m->last_err_safe = (uint32_t)e;
        u_safe = local_lqr(s->st.x);
    }

    /* 4-5. AI with deadline, validated with V1-V4 (SUP-3) */
    double u_ai = NAN;
    double u_applied = u_safe;
    m->v_now = lyap(s->st.x);
    if (s->have_ai) {
        double u = NAN;
        e = ask(&s->ai, &req, CANARY_TIMING_D_AI_NS, &u, &rtt);
        if (e == 0 && rtt > m->ai_rtt_max_ns) m->ai_rtt_max_ns = rtt;
        if (e != 0) m->miss_ai++;
        if (e == 0) u_ai = u;
        uint32_t viol = validate(e, u, s->u_prev, s->st.x);
        if (viol) {
            m->last_viol = viol;
            for (int i = 0; i < 4; i++)
                if (viol & (1u << i)) m->viol[i]++;
        }

        if (m->mode == CANARY_MODE_AI) {
            if (viol == 0) {
                u_applied = u;
            } else {
                /* Switch in this very tick: u_safe is applied below. */
                m->mode = CANARY_MODE_SAFE;
                m->switch_tick = m->tick;
                m->switch_reason = viol;
                m->switches++;
                m->ai_fallbacks++;
                s->good_ai = 0;
                LOGW("supervisor: AI rejected (V-bits 0x%x, errno %d, u=%f) at tick %llu -> SAFE", viol, e, u,
                     (unsigned long long)m->tick);
            }
        } else {
            /* SUP-4: hand control back only after T_recover ticks in which the AI
             * kept producing valid outputs AND the plant is well inside the
             * envelope (V(x) < c_in < c_max: hysteresis). */
            m->ai_fallbacks++;
            s->good_ai = (viol == 0 && m->v_now < CANARY_LQR_C_IN) ? s->good_ai + 1 : 0;
            if (s->good_ai >= RECOVER_TICKS) {
                m->mode = CANARY_MODE_AI;
                m->recover_tick = m->tick;
                LOGI("supervisor: AI valid and V(x) < c_in for %d ticks -> AI at tick %llu", RECOVER_TICKS,
                     (unsigned long long)m->tick);
            }
        }
    }

    /* 6. actuator */
    if (s->act.coid != -1) {
        canary_act_cmd_t cmd = {CANARY_MSG_ACT_CMD, (uint16_t)m->mode, req.seq, u_applied};
        canary_act_rep_t rep;
        uint64_t t0 = rt_now_ns();
        long r = ipc_send_deadline(s->act.coid, &cmd, sizeof cmd, &rep, sizeof rep, CANARY_TIMING_D_ACT_NS);
        rtt = rt_now_ns() - t0;
        if (r == -1) {
            m->miss_act++;
            link_fail(&s->act, errno);
        } else {
            if (rep.status != 0) m->miss_act++;
            if (rtt > m->act_rtt_max_ns) m->act_rtt_max_ns = rtt;
        }
    } else {
        m->miss_act++;
    }
    s->u_prev = u_applied;

    /* 8. metrics */
    m->u_safe = u_safe;
    m->u_ai = u_ai;
    m->u_applied = u_applied;
    m->t_ns = wake;
    uint64_t loop = rt_now_ns() - wake;
    if (loop > m->loop_max_ns) m->loop_max_ns = loop;
    m->tick++;
    canary_seq_write_begin(s->shm);
    s->shm->u.sup = *m;
    canary_seq_write_end(s->shm);
}

int main(int argc, char **argv)
{
    static sup_t sup;
    static char ai_name[64];
    sup_t *s = &sup;
    int opt;

    s->safe = (link_t){CANARY_NAME_CTRL_SAFE, -1, 0};
    s->act = (link_t){CANARY_NAME_ACTUATOR, -1, 0};
    s->ai = (link_t){ai_name, -1, 0};
    while ((opt = getopt(argc, argv, "a:")) != -1) {
        if (opt == 'a') {
            snprintf(ai_name, sizeof ai_name, "%s%s", CANARY_NAME_AI_PREFIX, optarg);
            s->have_ai = 1;
        } else {
            fprintf(stderr, "usage: supervisor [-a <ai-version>]\n");
            return 2;
        }
    }

    cp_params_default(&g_cp);
    log_init("supervisor");
    volatile int *stop = rt_install_stop_handler();

    s->shm = ipc_shm_create(CANARY_SHM_SUP);
    if (s->shm == NULL) {
        fprintf(stderr, "supervisor: shm: %s\n", strerror(errno));
        return 1;
    }
    memset(&s->shm->u.sup, 0, sizeof s->shm->u.sup);
    s->m.mode = s->have_ai ? CANARY_MODE_AI : CANARY_MODE_SAFE;

    name_attach_t *att = NULL;
    int chid = ipc_server_attach(CANARY_NAME_SUPERVISOR, _NTO_CHF_DISCONNECT | _NTO_CHF_COID_DISCONNECT, &att);
    if (chid == -1) {
        fprintf(stderr, "supervisor: name_attach: %s\n", strerror(errno));
        return 1;
    }
    int r = rt_set_fifo(CANARY_PRIO_SUPERVISOR);
    if (r != 0) {
        fprintf(stderr, "supervisor: SCHED_FIFO %d: %s\n", CANARY_PRIO_SUPERVISOR, strerror(r));
    }
    timer_t tid;
    int tcoid;
    if (rt_periodic_pulse_timer(chid, TICK_PULSE, CANARY_PRIO_SUPERVISOR, CANARY_TIMING_PERIOD_NS, &tid, &tcoid) != 0) {
        fprintf(stderr, "supervisor: timer: %s\n", strerror(errno));
        return 1;
    }
    LOGI("supervisor: started, ai=%s", s->have_ai ? ai_name : "(none)");
    fprintf(stderr, "supervisor: running (prio %d), ai=%s\n", CANARY_PRIO_SUPERVISOR, s->have_ai ? ai_name : "none");

    ipc_rxbuf_t msg;
    while (!*stop) {
        rcvid_t rcvid = MsgReceive(chid, &msg, sizeof msg, NULL);
        if (rcvid == -1) {
            continue;
        }
        if (ipc_handle_system(rcvid, &msg)) {
            continue;
        }
        if (rcvid == 0) {
            if (msg.pulse.code == TICK_PULSE) on_tick(s);
            continue;
        }
        MsgError(rcvid, ENOSYS); /* commands (CMD_SET_SHADOW, ...) arrive with MM-2 */
    }
    timer_delete(tid);
    name_detach(att, 0);
    LOGI("supervisor: stopped at tick %llu", (unsigned long long)s->m.tick);
    return 0;
}
