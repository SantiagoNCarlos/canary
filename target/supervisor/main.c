/*
 * supervisor - Canary's decision module (SUP-1..SUP-6).
 *
 * Main thread, every 10 ms (pulse timer, SCHED_FIFO 55), following "One 10 ms
 * tick" in docs/ARCHITECTURE.md:
 *   0. apply what the eval thread decided since the last tick: promote the
 *      shadow (atomic: the active pointer only changes between two ticks), or
 *      roll back a model on probation that rule (c) found guilty
 *   1. wait for the timer pulse
 *   2. read the plant state from shm (bounded seqlock read)
 *   3. ask ctrl_safe for u_safe            (MsgSend + TimerTimeout, D_safe)
 *   4. if an AI is active, ask it for u_ai  (through its caller thread,
 *      ai_call.c: the loop itself never sends to an AI and waits for the
 *      result on its own channel, TimerTimeout(RECEIVE), up to D_ai)
 *   5. authority and blame (section 4.5, common/rules.c):
 *        - x_k outside E: ctrl_safe commands, the AI is not blamed
 *        - x_k in E: u_ai is applied only if it passes V1-V4
 *        - guilty violations, rule (a) V1-V3 and rule (b) V4 counterfactual,
 *          count against the model; on probation they roll it back to the
 *          previous model IN THE SAME TICK (u_safe is applied in this tick)
 *        - when x_k leaves E, a rule (c) job goes to the eval thread
 *        - back to the AI only after T_recover ticks of valid outputs with
 *          V(x) < c_in (SUP-4)
 *   6. send u_applied to actuator_drv       (MsgSend + TimerTimeout, D_act)
 *   7. append this tick's record to the black box (shm ring, SHA-256 chained,
 *      BB-1); events are appended as they happen
 *   8. publish metrics in shm (/canary_sup) and wake the eval thread
 *
 * Errors handled on every call: ETIMEDOUT (deadline), ESRCH / EBADF (server
 * gone). AI connections are opened and closed only by the eval thread (SUP-8),
 * so this loop never calls the name server for them.
 *
 * Commands (CANARY_MSG_SUP_CMD on canary/supervisor, from model_mgr, MM-2):
 * SET_SHADOW <ver> and ROLLBACK, handled between ticks.
 *
 * Usage: supervisor [-a <ai-version>]     e.g. -a v2  -> canary/ai/v2 active
 *        (the start-up model is trusted: STABLE, no probation)
 *        supervisor -R                   HAM's restart after a supervisor died:
 *        no model active, ctrl_safe commands (ham_notify.c, ham_watch_self)
 *
 * Availability: the supervisor attaches its own pid to HAM with a restart
 * action (entity canary_supervisor). While it is down nothing commands the
 * plant: after stale_ns plant_sim applies u = 0 (PLT-3) until the restarted
 * supervisor sends again.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "canary_bb.h"
#include "canary_msg.h"
#include "canary_shm.h"
#include "cartpole.h"
#include "ham_notify.h"
#include "ipc.h"
#include "log.h"
#include "params.h"
#include "rt.h"
#include "rules.h"
#include "sup.h"

#define TICK_PULSE (_PULSE_CODE_MINAVAIL + 1)
#define RECOVER_TICKS CANARY_TIMING_T_RECOVER_TICKS /* T_recover */
#define REOPEN_INTERVAL_TICKS 100  /* retry a lost ctrl_safe / actuator connection once per second */
#define T_PROB_TICKS (CANARY_SHADOW_T_PROB_MS / (CANARY_TIMING_PERIOD_NS / 1000000))

static cp_params_t g_cp;
static sup_shared_t g_sh;

typedef struct {
    const char *name;
    int coid;
    uint64_t last_try_tick;
} link_t;

typedef struct {
    link_t safe, act;
    int active;  /* slot of the active model, -1 none */
    int standby; /* slot of the previous model (hot standby), -1 none */
    int ai_cmd;  /* 1: the AI commands (mode AI/PROBATION), 0: ctrl_safe (SAFE) */
    int prev_in_env;
    const canary_shm_t *plant_shm;
    canary_shm_t *shm;
    canary_sup_metrics_t m; /* private copy, published every tick */
    canary_plant_state_t st;
    uint32_t seq;
    uint32_t good_ai;
    int late_ticks; /* consecutive ticks whose AI call timed out (V1 blame debounce) */
    uint64_t prev_wake;
    uint64_t wake_ns;   /* this tick's wake-up */
    int sw_pending;     /* SUP-7: a switch to SAFE waits for the actuator's ack */
    uint64_t sw_det_tick, sw_det_ns;
    double u_prev;      /* command applied in the previous tick */
    double u_safe_prev;
    double u_ai_prev;   /* the active model's own last valid output (V3 blame) ... */
    uint64_t u_ai_prev_tick; /* ... the tick it was given in ... */
    int u_ai_prev_slot; /* ... and by which slot (-1: none) */
    timer_t tid;
    int have_timer;
    uint64_t t0_ns; /* first expiration of the tick timer (absolute) */
    uint32_t pf_n, prev_guilty, v1_follow, hang_streak;  /* platform faults since the last summary line; last tick's guilty bits */
    uint64_t pf_late_max, pf_log_tick;
    rt_late_t lat;
    canary_bb_t *bb;     /* black box ring (BB-1), NULL if it could not be mapped */
    uint8_t bb_prev[32]; /* hash of the last record written */
    int prob_slot;       /* slot promoted at prob_start_tick, -1 none (R5) */
    uint64_t eval_wd_last_ns; /* last kill request for an instance holding the eval thread (R1) */
} sup_t;

#define PLATFORM_LATE_NS ((uint64_t)CANARY_PLATFORM_LATE_US * 1000u)

/*
 * Wake-up lateness of this tick (rt_late_update in target/lib/rt.c: against the
 * timer's own phase, the best wake-up of the last second). Lateness of a whole
 * period or more is caught by the measured time between wake-ups.
 */
static uint64_t wake_lateness(sup_t *s, uint64_t wake)
{
    uint64_t late = s->have_timer ? rt_late_update(&s->lat, wake) : 0;
    if (s->prev_wake != 0 && wake - s->prev_wake > CANARY_TIMING_PERIOD_NS + CANARY_TIMING_PERIOD_NS / 2) {
        uint64_t over = wake - s->prev_wake - CANARY_TIMING_PERIOD_NS;
        if (over > late) late = over;
    }
    return late;
}

static void late_hist(canary_sup_metrics_t *m, uint64_t late)
{
    static const uint64_t edges[5] = {250000, 500000, 1000000, 2000000, 5000000};
    int b = 0;
    while (b < 5 && late >= edges[b]) b++;
    m->wake_late_hist[b]++;
    if (late > m->wake_late_max_ns) m->wake_late_max_ns = late;
}

static const char *slot_ver(int i)
{
    return i >= 0 ? g_sh.slots[i].ver : "";
}

static void set_ver(char dst[CANARY_VER_LEN], int slot)
{
    ver_copy(dst, slot >= 0 ? g_sh.slots[slot].ver : "");
}

/*
 * Black box (BB-1): one record per tick and one per event, SHA-256 chained
 * (common/canary_bb.c). Bounded: one hash of 224 bytes, no allocation.
 */
static void bb_put(sup_t *s, uint32_t type, const canary_event_t *e, uint32_t viol, uint32_t guilty,
                   uint32_t rtt_us, uint32_t late_us, uint32_t svc_us, uint32_t prev_svc_us)
{
    if (s->bb == NULL) return;
    canary_bb_rec_t r;
    memset(&r, 0, sizeof r);
    const canary_sup_metrics_t *m = &s->m;
    r.tick = m->tick;
    r.t_ns = rt_now_ns();
    r.type = type;
    r.mode = m->mode;
    r.viol = viol;
    r.guilty = guilty;
    r.ai_rtt_us = rtt_us;
    r.wake_late_us = late_us;
    r.ai_service_us = svc_us;
    r.ai_prev_service_us = prev_svc_us;
    memcpy(r.active_ver, m->active_ver, sizeof r.active_ver);
    int sh = atomic_load(&g_sh.shadow_pub);
    if (sh >= 0 && sh < SUP_SLOTS) ver_copy(r.shadow_ver, g_sh.slots[sh].ver);
    memcpy(r.x, s->st.x, sizeof r.x);
    r.u_ai = m->u_ai;
    union {
        uint64_t b;
        double d;
    } us = {.b = atomic_load(&g_sh.u_shadow_bits)};
    r.u_shadow = sh >= 0 ? us.d : NAN;
    r.u_safe = m->u_safe;
    r.u_applied = m->u_applied;
    if (e) r.ev = *e;
    bb_append(s->bb, &r, s->bb_prev);
    s->m.bb_head = atomic_load(&s->bb->head);
}

static void ev(sup_t *s, uint16_t type, uint16_t rule, uint32_t bits, double value, int slot)
{
    canary_event_push(&s->m.events, s->m.tick, type, rule, bits, value, slot >= 0 ? slot_ver(slot) : NULL);
    bb_put(s, BB_REC_EVENT, &s->m.events.ev[(s->m.events.count - 1) % CANARY_EV_N], 0, 0, 0, 0, 0, 0);
}

/* Events from the eval thread go into the black box too (main is its only writer). */
static void drain_eval_events(sup_t *s)
{
    uint32_t r = atomic_load_explicit(&g_sh.evq_r, memory_order_relaxed);
    uint32_t w = atomic_load_explicit(&g_sh.evq_w, memory_order_acquire);
    for (int k = 0; r != w && k < EVQ_N; k++, r++) {
        canary_event_t e = g_sh.evq[r % EVQ_N];
        bb_put(s, BB_REC_EVENT, &e, 0, 0, 0, 0, 0, 0);
    }
    atomic_store_explicit(&g_sh.evq_r, r, memory_order_release);
    s->m.bb_evq_dropped = atomic_load(&g_sh.evq_dropped);
}

static void refresh_roles(sup_t *s)
{
    set_ver(s->m.active_ver, s->active);
    set_ver(s->m.standby_ver, s->standby);
}

/* Re-open a lost ctrl_safe / actuator connection, at most once per
 * REOPEN_INTERVAL_TICKS (failure path only; these are trusted processes). */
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

static canary_ctrl_rep_t g_last_rep; /* last AI reply (service-time diagnostics) */

/* Hand a broken AI connection to the eval thread (it closes and re-opens). */
static void slot_drop_coid(sup_t *s, int slot, int coid, int err)
{
    int expect = coid;
    if (atomic_compare_exchange_strong(&g_sh.slots[slot].coid, &expect, -1)) {
        atomic_store(&g_sh.slots[slot].stale_coid, coid);
        ev(s, CANARY_EV_LOST, 0, (uint32_t)err, 0.0, slot);
        LOGW("supervisor: lost %s (errno %d)", g_sh.slots[slot].name, err);
    }
}

static void to_safe(sup_t *s, uint32_t viol, uint32_t guilty, int rule)
{
    canary_sup_metrics_t *m = &s->m;
    s->ai_cmd = 0;
    s->good_ai = 0;
    m->switch_tick = m->tick;
    m->switch_reason = viol;
    m->switches++;
    s->sw_pending = 1; /* SUP-7: measured when the actuator acknowledges u_safe */
    s->sw_det_tick = m->tick;
    s->sw_det_ns = rt_now_ns();
    if (!guilty && (viol & CANARY_V_OUTSIDE)) m->authority_switches++;
    ev(s, CANARY_EV_SAFE, (uint16_t)(guilty ? rule : 0), viol, m->v_now, s->active);
}

/* Roll the active model back to the standby (or to ctrl_safe only). The
 * caller has already applied u_safe in this tick; the previous model takes
 * over after the recovery hysteresis. */
static void rollback(sup_t *s, int rule, uint32_t bits)
{
    canary_sup_metrics_t *m = &s->m;
    int bad = s->active;
    if (bad < 0) return;
    if (s->ai_cmd) to_safe(s, bits, bits, rule);
    ev(s, CANARY_EV_ROLLBACK, (uint16_t)rule, bits, m->v_now, bad);
    LOGW("supervisor: ROLLBACK %s -> %s (rule %c, bits 0x%x) at tick %llu", slot_ver(bad),
         s->standby >= 0 ? slot_ver(s->standby) : "ctrl_safe", (rule >= 1 && rule <= 3) ? "abc"[rule - 1] : 'm', bits,
         (unsigned long long)m->tick);
    atomic_store(&g_sh.slots[bad].dead, 1);
    s->active = s->standby;
    s->standby = -1;
    s->prob_slot = -1;
    m->life = s->active >= 0 ? CANARY_LIFE_STABLE : CANARY_LIFE_NONE;
    m->rollbacks++;
    s->good_ai = 0;
    s->late_ticks = 0;
    s->hang_streak = 0;
    refresh_roles(s);
}

static void promote(sup_t *s, int slot)
{
    canary_sup_metrics_t *m = &s->m;
    if (s->standby >= 0) atomic_store(&g_sh.slots[s->standby].dead, 1);
    s->standby = s->active;
    s->active = slot;
    m->life = CANARY_LIFE_PROBATION;
    m->prob_start_tick = m->tick;
    s->prob_slot = slot;
    m->promotions++;
    s->good_ai = 0;
    s->late_ticks = 0;
    s->hang_streak = 0;
    refresh_roles(s);
    ev(s, CANARY_EV_PROMOTE, 0, 0, 0.0, slot);
    LOGI("supervisor: PROMOTED %s (standby %s), probation %d ticks, %s at tick %llu", slot_ver(slot),
         s->standby >= 0 ? slot_ver(s->standby) : "none", T_PROB_TICKS, s->ai_cmd ? "commanding" : "SAFE until recovery",
         (unsigned long long)m->tick);
}

static void apply_eval_decisions(sup_t *s)
{
    int p = atomic_exchange(&g_sh.promote_slot, -1);
    if (p >= 0) promote(s, p);
    int g = atomic_exchange(&g_sh.guilty_c_slot, -1);
    if (g >= 0) {
        const uint64_t jt = atomic_load(&g_sh.guilty_c_tick);
        s->m.guilty[RULE_C]++;
        s->m.last_guilty_rule = RULE_C;
        /* Review R5: the verdict arrives a few ticks after the excursion (more
         * under load). What counts is when the excursion happened: one inside
         * the probation window rolls back even if the window has closed since. */
        const int in_prob = s->m.life == CANARY_LIFE_PROBATION ||
                            (s->prob_slot == g && jt >= s->m.prob_start_tick &&
                             jt - s->m.prob_start_tick < (uint64_t)T_PROB_TICKS);
        if (g == s->active && in_prob) {
            rollback(s, RULE_C, 0);
        } else {
            LOGW("supervisor: rule (c) found %s guilty; %s, no rollback", slot_ver(g),
                 g == s->active ? "active model is STABLE" : "no longer active");
        }
    }
}

/*
 * Review R1: an AI instance that holds the eval thread (see sup.h). Ask
 * model_mgr to kill it through the hang-kill request (HAM-1), once a second
 * while it lasts; the kill releases the eval thread's call, and the shadow is
 * rejected as lost (an active instance is restarted by HAM, SUP-8). model_mgr
 * finds the pid from the version if the slot's pid is not known yet.
 */
static void eval_watchdog(sup_t *s, uint64_t now)
{
    const int slot = atomic_load(&g_sh.eval_ai_slot);
    if (slot < 0 || slot >= SUP_SLOTS) return;
    const uint64_t since = atomic_load(&g_sh.eval_ai_since_ns);
    if (now < since || now - since < EVAL_AI_WDOG_NS) return;
    if (s->eval_wd_last_ns != 0 && now - s->eval_wd_last_ns < EVAL_AI_WDOG_REPEAT_NS) return;
    s->eval_wd_last_ns = now;
    canary_sup_metrics_t *m = &s->m;
    const int pid = atomic_load(&g_sh.slots[slot].pid);
    m->hang_pid = pid > 0 ? (uint32_t)pid : 0;
    ver_copy(m->hang_ver, g_sh.slots[slot].ver);
    m->hang_seq++;
    ev(s, CANARY_EV_HANG, 1, m->hang_pid, 0.0, slot);
    LOGW("supervisor: %s holds the eval thread for %llu ms: kill request #%llu for pid %u (review R1)",
         m->hang_ver, (unsigned long long)((now - since) / 1000000u), (unsigned long long)m->hang_seq, m->hang_pid);
}

static uint32_t mode_of(const sup_t *s)
{
    if (!s->ai_cmd) return CANARY_MODE_SAFE;
    return s->m.life == CANARY_LIFE_PROBATION ? CANARY_MODE_PROBATION : CANARY_MODE_AI;
}

static void on_tick(sup_t *s)
{
    canary_sup_metrics_t *m = &s->m;
    const uint64_t wake = rt_now_ns();
    s->wake_ns = wake;
    uint64_t rtt = 0;
    const uint64_t late = wake_lateness(s, wake);
    late_hist(m, late);
    int platform = late > PLATFORM_LATE_NS;
    int platform_why = platform ? 1 : 0;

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

    apply_eval_decisions(s);
    eval_watchdog(s, wake);
    drain_eval_events(s);
    link_maybe_open(&s->safe, m->tick);
    link_maybe_open(&s->act, m->tick);

    /* 2. state */
    if (s->plant_shm == NULL) {
        s->plant_shm = ipc_shm_open_ro(CANARY_SHM_PLANT);
    }
    /* Review R3: read into a temporary and keep it only if consistent; a
     * failed read leaves the last good state, never a mix of two plant ticks */
    canary_plant_state_t st_new;
    if (s->plant_shm == NULL || canary_seq_read(s->plant_shm, &st_new, sizeof st_new, 8) != 0) {
        m->stale_state++;
    } else {
        s->st = st_new;
    }
    const double *x = s->st.x;
    const int in_env = rules_in_env(x);
    m->in_env = (uint32_t)in_env;
    m->v_now = rules_V(x);
    if (!in_env) m->outside_ticks++;

    canary_ctrl_req_t req;
    req.type = CANARY_MSG_CTRL_REQ;
    req.flags = 0;
    req.seq = ++s->seq;
    memcpy(req.x, x, sizeof req.x);

    /* 3. safe controller */
    double u_safe = 0.0;
    int e = 0;
    if (s->safe.coid == -1) {
        e = ENOTCONN;
    } else {
        canary_ctrl_rep_t rep;
        uint64_t t0 = rt_now_ns();
        long r = ipc_send_deadline(s->safe.coid, &req, sizeof req, &rep, sizeof rep, CANARY_TIMING_D_SAFE_NS);
        rtt = rt_now_ns() - t0;
        if (r == -1) {
            e = errno;
            link_fail(&s->safe, e);
        } else if (rep.seq != req.seq || rep.status != 0 || !isfinite(rep.u)) {
            e = EBADMSG; /* a non-finite u_safe would pass the clamp below (review R14) */
        } else {
            u_safe = rep.u;
        }
    }
    if (e == 0) {
        if (rtt > m->safe_rtt_max_ns) m->safe_rtt_max_ns = rtt;
        m->rtt_hist[CANARY_RTT_SAFE][canary_rtt_bin(rtt)]++;
        if (u_safe > CANARY_PLANT_U_MAX) u_safe = CANARY_PLANT_U_MAX;
        if (u_safe < -CANARY_PLANT_U_MAX) u_safe = -CANARY_PLANT_U_MAX;
    } else {
        m->miss_safe++;
        m->last_err_safe = (uint32_t)e;
        u_safe = rules_lqr(x); /* last line of defense: local copy of the LQR law */
    }

    /* x_k just left E: rule (c) job for the eval thread (active and shadow) */
    if (s->prev_in_env && !in_env) {
        job_t j = {m->tick, {x[0], x[1], x[2], x[3]}, s->active, 0};
        sl_write(&g_sh.job_seq, &g_sh.job, &j, sizeof j);
        m->excursions++;
        ev(s, CANARY_EV_EXCURSION, 0, 0, m->v_now, s->active);
    }
    s->prev_in_env = in_env;

    /* 4-5. AI with deadline, authority and blame (section 4.5) */
    uint32_t tick_viol = 0, tick_guilty = 0, tick_rtt_us = 0, tick_svc_us = 0, tick_prev_svc_us = 0;
    double u_ai = NAN;
    double u_applied = u_safe;
    if (s->active >= 0) {
        const int slot = s->active;
        double u = NAN;
        int coid = atomic_load(&g_sh.slots[slot].coid);
        int busy = 0, own_fault = 0;
        canary_ctrl_rep_t rep_ai;
        e = ai_call(slot, coid, &req, CANARY_TIMING_D_AI_NS, &u, &rtt, &rep_ai, &busy, &own_fault);
        if (own_fault) {
            /* the supervisor's own channels failed: u_safe this tick, the model is not blamed */
            platform = 1;
            platform_why |= 4;
        }
        if (e == 0) g_last_rep = rep_ai;
        if (busy) m->ai_caller_busy++;
        if (e == 0 && rtt > m->ai_rtt_max_ns) m->ai_rtt_max_ns = rtt;
        if (e == 0) m->rtt_hist[CANARY_RTT_AI][canary_rtt_bin(rtt)]++;
        if (e != 0) m->miss_ai++;
        if (coid != -1) {
            static const uint64_t edges[6] = {100000, 250000, 500000, 1000000, 2000000, 3000000};
            int b = 0;
            while (b < 6 && rtt >= edges[b]) b++;
            m->ai_rtt_hist[e == ETIMEDOUT ? 6 : b]++;
        }
        if (e == ESRCH || e == EBADF) slot_drop_coid(s, slot, coid, e);
        if (e == 0) u_ai = u;
        /* a fault of the supervisor's own channels says nothing about the model:
         * it neither extends nor breaks its run of timeouts */
        if (!own_fault) s->late_ticks = (e == ETIMEDOUT) ? s->late_ticks + 1 : 0;
        /* the deadline itself fired late: the supervisor did not get the CPU back in time
         * (not when the caller was still busy: then rtt is the age of the stuck request) */
        if (e == ETIMEDOUT && !busy && rtt > (uint64_t)CANARY_TIMING_D_AI_NS + PLATFORM_LATE_NS) {
            platform = 1;
            platform_why |= 2;
        }
        /* V3 blame uses the model's own output of the previous tick, applied
         * or not (in SAFE it is not): none after a missed reply or a role change */
        const double own_prev =
            (s->u_ai_prev_slot == slot && s->u_ai_prev_tick + 1 == m->tick) ? s->u_ai_prev : NAN;
        rules_in_t rin = {e, s->late_ticks, platform, u, s->u_prev, u_safe, s->u_safe_prev, x, own_prev};
        rules_check_t chk = rules_check(&g_cp, &rin);
        if (e == 0 && isfinite(u)) {
            s->u_ai_prev = u;
            s->u_ai_prev_tick = m->tick;
            s->u_ai_prev_slot = slot;
        } else {
            s->u_ai_prev_slot = -1;
        }
        tick_viol = chk.viol;
        tick_guilty = chk.guilty;
        /* hang detection (HAM-1, availability): a run of blamed timeouts. A
         * platform-fault tick neither counts nor breaks the run; a reply does.
         * At ham.hang_kill_v1, ask model_mgr to kill the instance (HAM then
         * restarts it). Safety does not wait for this: ctrl_safe already
         * commands since the first late tick. */
        if (own_fault) {
            /* not the model's: the run is left as it is */
        } else if (e == ETIMEDOUT) {
            if (chk.guilty & CANARY_V_DEADLINE) s->hang_streak++;
        } else {
            s->hang_streak = 0;
        }
        m->hang_streak = s->hang_streak;
        if (s->hang_streak == CANARY_HAM_HANG_KILL_V1) {
            int pid = atomic_load(&g_sh.slots[slot].pid);
            m->hang_pid = pid > 0 ? (uint32_t)pid : 0;
            ver_copy(m->hang_ver, slot_ver(slot));
            m->hang_seq++;
            ev(s, CANARY_EV_HANG, 0, m->hang_pid, 0.0, slot);
            LOGW("supervisor: %s hung (%u blamed timeouts in a row): kill request #%llu for pid %u", slot_ver(slot),
                 s->hang_streak, (unsigned long long)m->hang_seq, m->hang_pid);
        }
        tick_rtt_us = (uint32_t)(rtt / 1000u);
        if (e == 0) {
            tick_svc_us = g_last_rep.service_us;
            tick_prev_svc_us = g_last_rep.prev_service_us;
        }
        if (chk.viol & ~CANARY_V_OUTSIDE) {
            m->last_viol = chk.viol;
            for (int i = 0; i < 4; i++)
                if (chk.viol & (1U << (unsigned)i)) m->viol[i]++;
        }
        if (chk.guilty) {
            m->guilty[chk.rule]++;
            m->last_guilty = chk.guilty;
            m->last_guilty_rule = (uint32_t)chk.rule;
        }
        /* diagnostics: every blamed V1 that starts an episode, in any mode */
        if (chk.guilty & CANARY_V_DEADLINE) m->v1_blamed++;
        if ((chk.guilty & CANARY_V_DEADLINE) && !(s->prev_guilty & CANARY_V_DEADLINE)) {
            LOGW("supervisor: V1 blamed on %s (%s, %s): errno %d, ai_rtt %llu us, woke %llu us late, eval twin %s, "
                 "tick %llu",
                 slot_ver(slot), s->ai_cmd ? "commanding" : "SAFE",
                 m->life == CANARY_LIFE_PROBATION ? "PROBATION" : "STABLE", e, (unsigned long long)(rtt / 1000),
                 (unsigned long long)(late / 1000), atomic_load(&g_sh.twin_busy) ? "busy" : "idle",
                 (unsigned long long)m->tick);
        }
        s->prev_guilty = chk.guilty;
        /* diagnostics: the first reply after a blamed V1 says how long the late
         * request took inside ctrl_ai (prev_service_us) and whether its reply
         * found the supervisor gone (prev_reply_err) */
        if (chk.guilty & CANARY_V_DEADLINE) {
            s->v1_follow = 1;
        } else if (s->v1_follow && e == 0) {
            s->v1_follow = 0;
            LOGW("supervisor: V1 follow-up on %s: the late request took %u us inside ctrl_ai (its reply: errno %d); "
                 "this one %u us, tick %llu",
                 slot_ver(slot), g_last_rep.prev_service_us, g_last_rep.prev_reply_err, g_last_rep.service_us,
                 (unsigned long long)m->tick);
        } else {
            /* no follow-up pending (MISRA 15.7) */
        }

        if (s->ai_cmd) {
            if (chk.viol == 0) {
                u_applied = u;
            } else {
                /* Switch in this very tick: u_safe is applied below. */
                to_safe(s, chk.viol, chk.guilty, chk.rule);
                m->ai_fallbacks++;
                LOGW("supervisor: %s -> SAFE (bits 0x%x, %s, errno %d, u=%f, V=%.1f, ai_rtt %llu us, woke %llu us late, eval twin %s) "
                     "at tick %llu",
                     slot_ver(slot), chk.viol,
                     chk.guilty ? (chk.rule == RULE_A ? "guilty (a)" : "guilty (b)") : (platform ? "platform fault" : "not blamed"),
                     e, u, m->v_now, (unsigned long long)(rtt / 1000), (unsigned long long)(late / 1000),
                     atomic_load(&g_sh.twin_busy) ? "busy" : "idle",
                     (unsigned long long)m->tick);
            }
        } else {
            /* SUP-4 hysteresis: valid outputs AND V(x) < c_in (< c_max) for T_recover ticks */
            m->ai_fallbacks++;
            s->good_ai = (chk.viol == 0 && m->v_now < CANARY_LQR_C_IN) ? s->good_ai + 1 : 0;
            if (s->good_ai >= RECOVER_TICKS) {
                s->ai_cmd = 1;
                m->recover_tick = m->tick;
                ev(s, CANARY_EV_RECOVER, 0, 0, m->v_now, slot);
                LOGI("supervisor: %s valid and V(x) < c_in for %d ticks -> AI at tick %llu", slot_ver(slot),
                     RECOVER_TICKS, (unsigned long long)m->tick);
            }
        }
        /* Probation: a guilty violation (a)/(b) rolls back in this tick. */
        if (chk.guilty && m->life == CANARY_LIFE_PROBATION) rollback(s, chk.rule, chk.guilty);
    }

    if (m->life == CANARY_LIFE_PROBATION && m->tick - m->prob_start_tick >= T_PROB_TICKS) {
        m->life = CANARY_LIFE_STABLE;
        ev(s, CANARY_EV_STABLE, 0, 0, 0.0, s->active);
        LOGI("supervisor: %s passed probation -> STABLE at tick %llu", slot_ver(s->active),
             (unsigned long long)m->tick);
    }
    m->mode = mode_of(s);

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
            m->rtt_hist[CANARY_RTT_ACT][canary_rtt_bin(rtt)]++;
            if (s->sw_pending && rep.status == 0 && m->mode == CANARY_MODE_SAFE) {
                /* SUP-7: detection -> switch, as applied by the actuator */
                const uint64_t ack = t0 + rtt;
                const uint32_t det_us = (uint32_t)((ack - s->sw_det_ns) / 1000u);
                const uint32_t tick_us = (uint32_t)((ack - s->wake_ns) / 1000u);
                const uint32_t ticks = (uint32_t)(m->tick - s->sw_det_tick);
                m->sw_det_us_last = det_us;
                m->sw_tick_us_last = tick_us;
                m->sw_ticks_last = ticks;
                if (det_us > m->sw_det_us_max) m->sw_det_us_max = det_us;
                if (tick_us > m->sw_tick_us_max) m->sw_tick_us_max = tick_us;
                if (ticks > m->sw_ticks_max) m->sw_ticks_max = ticks;
                m->sw_measured++;
                s->sw_pending = 0;
            }
        }
    } else {
        m->miss_act++;
    }
    s->u_prev = u_applied;
    s->u_safe_prev = u_safe;
    if (platform) {
        m->platform_faults++;
        if (platform_why & 1) m->platform_wake++;
        if (platform_why & 2) m->platform_timeout++;
        if (late > s->pf_late_max) s->pf_late_max = late;
        s->pf_n++;
    }
    /* one summary line per second at most: at ~850 platform faults per minute
     * under QEMU, one line each would flood the slog2 buffer */
    if (s->pf_n && m->tick - s->pf_log_tick >= 100) {
        LOGW("supervisor: %u platform fault tick(s) up to tick %llu (worst wake-up %llu us late): nothing blamed in them",
             s->pf_n, (unsigned long long)m->tick, (unsigned long long)(s->pf_late_max / 1000));
        s->pf_n = 0;
        s->pf_late_max = 0;
        s->pf_log_tick = m->tick;
    }

    /* 8. metrics, then wake the eval thread with this tick's snapshot */
    m->u_safe = u_safe;
    m->u_ai = u_ai;
    m->u_applied = u_applied;
    m->t_ns = wake;
    /* 7. black box record of this tick (BB-1), cost measured */
    uint64_t tb = rt_now_ns();
    bb_put(s, BB_REC_TICK, NULL, tick_viol, tick_guilty, tick_rtt_us, (uint32_t)(late / 1000u), tick_svc_us,
           tick_prev_svc_us);
    uint64_t cost = rt_now_ns() - tb;
    if (cost > m->bb_cost_max_ns) m->bb_cost_max_ns = cost;
    m->bb_cost_sum_ns += cost;
    m->bb_cost_n++;
    tickdata_t td = {m->tick, {x[0], x[1], x[2], x[3]}, u_safe, in_env, s->active, platform, (int32_t)m->life};
    sl_write(&g_sh.tick_seq, &g_sh.tick, &td, sizeof td);
    uint64_t loop = rt_now_ns() - wake;
    if (loop > m->loop_max_ns) m->loop_max_ns = loop;
    m->tick++;
    canary_seq_write_begin(s->shm);
    s->shm->u.sup = *m;
    canary_seq_write_end(s->shm);
    if (atomic_exchange(&g_sh.eval_waiting, 0)) {
        /* review R13: if the pulse cannot be queued, try again next tick */
        if (MsgSendPulse(g_sh.eval_coid, CANARY_PRIO_SUPERVISOR_EVAL, EVAL_PULSE_TICK, 0) == -1) {
            atomic_store(&g_sh.eval_waiting, 1);
        }
    }
}

static int valid_ver(const char *v)
{
    size_t n = strnlen(v, CANARY_VER_LEN);
    if (n == 0 || n >= CANARY_VER_LEN) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = v[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
              c == '.')) {
            return 0;
        }
    }
    return 1;
}

/* CANARY_MSG_SUP_CMD from model_mgr, handled between ticks. */
static void on_command(sup_t *s, rcvid_t rcvid, const canary_sup_cmd_t *c)
{
    canary_status_rep_t rep = {EOK, 0};
    if (c->cmd == CANARY_SUP_CMD_SET_SHADOW) {
        char ver[CANARY_VER_LEN];
        memcpy(ver, c->ver, sizeof ver);
        ver[CANARY_VER_LEN - 1] = '\0';
        if (!valid_ver(ver)) {
            rep.status = EINVAL;
        } else if (atomic_load(&g_sh.req_shadow)) {
            rep.status = EBUSY;
        } else {
            memcpy(g_sh.req_ver, ver, sizeof ver);
            atomic_store_explicit(&g_sh.req_shadow, 1, memory_order_release);
            LOGI("supervisor: SET_SHADOW %s", ver);
        }
    } else if (c->cmd == CANARY_SUP_CMD_ROLLBACK) {
        if (s->active < 0) {
            rep.status = ENOENT;
        } else {
            rollback(s, RULE_NONE, 0);
            s->m.mode = mode_of(s);
        }
    } else {
        rep.status = ENOSYS;
    }
    MsgReply(rcvid, EOK, &rep, sizeof rep);
}

int main(int argc, char **argv)
{
    static sup_t sup;
    sup_t *s = &sup;
    const char *initial = NULL;
    int restarted = 0;
    int opt;

    s->safe = (link_t){CANARY_NAME_CTRL_SAFE, -1, 0};
    s->act = (link_t){CANARY_NAME_ACTUATOR, -1, 0};
    s->active = s->standby = -1;
    s->prob_slot = -1;
    s->u_ai_prev_slot = -1;
    s->prev_in_env = 1;
    g_sh.runmask = CANARY_PLATFORM_RUNMASK;
    while ((opt = getopt(argc, argv, "a:X:c:R")) != -1) {
        if (opt == 'R') {
            restarted = 1;
            continue;
        }
        if (opt == 'c') {
            errno = 0; /* MISRA 22.8 */
            g_sh.runmask = strtoull(optarg, NULL, 0);
            if (errno != 0) g_sh.runmask = 0;
            continue;
        }
        if (opt == 'a' && valid_ver(optarg)) {
            initial = optarg;
        } else if (opt == 'X' && valid_ver(optarg)) {
            ver_copy(g_sh.stress_ver, optarg); /* experiment: twin rollouts in a loop on canary/ai/<ver> */
        } else {
            fprintf(stderr, "usage: supervisor [-a <ai-version>] [-X <stress-ver>] [-c <runmask>] [-R]\n");
            return 2;
        }
    }

    if (restarted) initial = NULL; /* after a crash no model is trusted: ctrl_safe commands */

    cp_params_default(&g_cp);
    log_init("supervisor");
    volatile int *stop = rt_install_stop_handler();
    for (int i = 0; i < SUP_SLOTS; i++) {
        atomic_store(&g_sh.slots[i].coid, -1);
        atomic_store(&g_sh.slots[i].pid, -1);
        atomic_store(&g_sh.slots[i].stale_coid, -1);
    }
    atomic_store(&g_sh.promote_slot, -1);
    atomic_store(&g_sh.guilty_c_slot, -1);

    s->shm = ipc_shm_create(CANARY_SHM_SUP);
    if (s->shm == NULL) {
        fprintf(stderr, "supervisor: shm: %s\n", strerror(errno));
        return 1;
    }
    memset(&s->shm->u.sup, 0, sizeof s->shm->u.sup);

    /* black box: map (or create) the ring; a restarted supervisor continues the chain */
    int created = 0;
    /* 0600: only root reads the flight recorder (the dumps are 0600 in a 0700 dir) */
    s->bb = ipc_shm_create_size(CANARY_SHM_BB, BB_SHM_SIZE(BB_RECORDS), 0600, &created);
    if (s->bb == NULL) {
        fprintf(stderr, "supervisor: black box %s: %s (running without it)\n", CANARY_SHM_BB, strerror(errno));
    } else {
        if (created || !bb_valid(s->bb, BB_RECORDS)) bb_init(s->bb, BB_RECORDS);
        bb_last_hash(s->bb, s->bb_prev);
        LOGI("supervisor: black box %s, %u records, continuing the chain at seq %llu", CANARY_SHM_BB, BB_RECORDS,
             (unsigned long long)atomic_load(&s->bb->head));
    }
    atomic_store(&g_sh.shadow_pub, -1);
    if (initial) {
        /* start-up model: slot 0, trusted (STABLE), connected before the loop */
        slot_t *sl = &g_sh.slots[0];
        atomic_store(&sl->in_use, 1);
        ver_copy(sl->ver, initial);
        snprintf(sl->name, sizeof sl->name, "%s%s", CANARY_NAME_AI_PREFIX, initial);
        atomic_store(&sl->coid, name_open(sl->name, 0));
        atomic_store(&sl->pid, ipc_coid_pid(atomic_load(&sl->coid)));
        s->active = 0;
        s->ai_cmd = 1;
        s->m.life = CANARY_LIFE_STABLE;
        refresh_roles(s);
    }
    s->m.mode = mode_of(s);

    name_attach_t *att = NULL;
    /* review R12: fixed priority, so a command (from model_mgr at 30) is handled
     * at the supervisor's own priority, like the tick pulse (QNX-3) */
    int chid = ipc_server_attach(CANARY_NAME_SUPERVISOR,
                                 _NTO_CHF_DISCONNECT | _NTO_CHF_COID_DISCONNECT | _NTO_CHF_FIXED_PRIORITY, &att);
    if (chid == -1) {
        fprintf(stderr, "supervisor: name_attach: %s\n", strerror(errno));
        return 1;
    }
    if (eval_start(&g_sh) != 0) {
        fprintf(stderr, "supervisor: eval thread: %s\n", strerror(errno));
        return 1;
    }
    if (ai_call_start(&g_sh) != 0) {
        fprintf(stderr, "supervisor: AI caller threads: %s\n", strerror(errno));
        return 1;
    }
    int r = rt_set_fifo(CANARY_PRIO_SUPERVISOR);
    if (r != 0) {
        fprintf(stderr, "supervisor: SCHED_FIFO %d: %s\n", CANARY_PRIO_SUPERVISOR, strerror(r));
    }
    r = rt_set_runmask(g_sh.runmask);
    if (r != 0) fprintf(stderr, "supervisor: runmask 0x%llx: %s\n", (unsigned long long)g_sh.runmask, strerror(r));
    else if (g_sh.runmask) LOGI("supervisor: runmask 0x%llx (every thread)", (unsigned long long)g_sh.runmask);
    timer_t tid;
    int tcoid;
    if (rt_periodic_pulse_timer_abs(chid, TICK_PULSE, CANARY_PRIO_SUPERVISOR, CANARY_TIMING_PERIOD_NS, &tid, &tcoid,
                                    &s->t0_ns) != 0) {
        fprintf(stderr, "supervisor: timer: %s\n", strerror(errno));
        return 1;
    }
    s->tid = tid;
    s->have_timer = 1;
    rt_late_init(&s->lat, s->t0_ns, CANARY_TIMING_PERIOD_NS);
    if (restarted) {
        LOGW("supervisor: restarted by HAM after the previous supervisor died: no model active, ctrl_safe commands");
    }
    LOGI("supervisor: started, active=%s", initial ? initial : "(none)");
    bb_put(s, BB_REC_START, NULL, restarted ? BB_START_RESTARTED : 0u, 0, 0, 0, 0, 0);

    /* availability: HAM restarts this supervisor if it dies (same runmask, -R) */
    char self[PATH_MAX];
    if (realpath(argv[0], self) == NULL) snprintf(self, sizeof self, "%s", argv[0]);
    char line[PATH_MAX + 48];
    snprintf(line, sizeof line, "%s -R -c 0x%llx", self, (unsigned long long)g_sh.runmask);
    (void)ham_watch_self(line, restarted);
    fprintf(stderr, "supervisor: running (prio %d, eval %d), active=%s\n", CANARY_PRIO_SUPERVISOR,
            CANARY_PRIO_SUPERVISOR_EVAL, initial ? initial : "none");

    ipc_rxbuf_t msg;
    while (!*stop) {
        struct _msg_info info;
        rcvid_t rcvid = MsgReceive(chid, &msg, sizeof msg, &info);
        if (rcvid == -1) {
            continue;
        }
        if (rcvid > 0 && !ipc_client_ok(&info, "supervisor")) {
            MsgError(rcvid, EPERM); /* ISO-2: not a legitimate client */
            continue;
        }
        if (ipc_handle_system(rcvid, &msg)) {
            continue;
        }
        if (rcvid == 0) {
            if (msg.pulse.code == TICK_PULSE) on_tick(s);
            continue;
        }
        if (ipc_refuse_short(rcvid, &info, sizeof(canary_sup_cmd_t))) continue; /* review R15 */
        if (msg.type == CANARY_MSG_SUP_CMD) {
            on_command(s, rcvid, (const canary_sup_cmd_t *)&msg);
            continue;
        }
        MsgError(rcvid, ENOSYS);
    }
    ham_unwatch_self(); /* a clean exit is not a death */
    timer_delete(tid);
    ai_call_stop();
    eval_stop(&g_sh);
    name_detach(att, 0);
    LOGI("supervisor: stopped at tick %llu", (unsigned long long)s->m.tick);
    return 0;
}
