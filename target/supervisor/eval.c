/*
 * eval.c - the supervisor's evaluation thread (SUP-5, rule (c), SUP-8).
 *
 * Runs at SCHED_FIFO 25 (CANARY_PRIO_SUPERVISOR_EVAL), below every process on
 * the control path, so nothing it does can delay the 10 ms loop. The main
 * thread wakes it with a pulse on a private channel once per tick (only when
 * it is idle). On every wake-up it:
 *
 *   1. housekeeping of the AI connection slots: closes connections the main
 *      thread dropped, frees slots whose role ended, re-opens lost
 *      connections (an instance restarted by HAM registers the same name:
 *      SUP-8), at most once per reopen_ms per slot
 *   2. takes a new shadow request (CMD_SET_SHADOW from model_mgr) and opens it
 *   3. rule (c): when the main loop reports that x_k left the envelope, runs
 *      twin rollouts of verdict_steps ticks from x_k with the AI (MsgSend with
 *      CANARY_CTRL_F_TWIN) and with the local LQR, for the active model and
 *      the shadow; a guilty active model is reported to the main thread
 *      (rollback if on probation), a guilty shadow is rejected
 *   4. live check of the shadow on the real state: u_shadow is validated with
 *      the same rules as the active model (V3 against the shadow's own
 *      previous output); any guilty violation rejects it
 *   5. every rollout_period_ms, a twin rollout of rollout_steps ticks from the
 *      current state plus a random perturbation (V = U(0, rho) c_max), which
 *      passes if it never leaves E
 *   6. promotion criterion over w_eval_ms: at least n_min rollouts, success
 *      rate >= r_min, and no guilty violation (any guilty violation already
 *      rejected it) -> hand the slot to the main thread, which promotes it
 *      atomically between two ticks
 *
 * A twin call that misses its deadline makes that rollout inconclusive (not
 * counted): a shadow that really hangs is caught by the live check (V1).
 * Twin work (rollouts and rule (c)) runs in chunks of at most
 * eval_steps_per_tick AI calls per wake-up, so it never bursts.
 *
 * QNX calls (SDP 8.0 docs):
 *   ChannelCreate(_NTO_CHF_FIXED_PRIORITY): the channel is not private
 *     because HAM delivers its HAM-2 pulses to it from its own process; fixed
 *     priority so no pulse changes the eval thread's priority (25). A STOP
 *     pulse is honoured only together with the stop flag.
 *     https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/channelcreate.html
 *   MsgSendPulse() is non-blocking for the sender ("Blocking states: None")
 *     https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/m/msgsendpulse.html
 *   pthread_attr_setinheritsched(PTHREAD_EXPLICIT_SCHED) + setschedparam: the
 *     thread starts at 25 instead of inheriting the creator's priority
 *     https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/p/pthread_attr_setinheritsched.html
 *   name_close() closes the side-channel connection from name_open()
 *     https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/n/name_close.html
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "canary_msg.h"
#include "cartpole.h"
#include "ham_notify.h"
#include "ipc.h"
#include "log.h"
#include "params.h"
#include "rt.h"
#include "rules.h"
#include "sup.h"

#define TICK_MS (CANARY_TIMING_PERIOD_NS / 1000000)
#define ROLLOUT_PERIOD_TICKS (CANARY_SHADOW_ROLLOUT_PERIOD_MS / TICK_MS)
#define W_EVAL_TICKS (CANARY_SHADOW_W_EVAL_MS / TICK_MS)
#define REOPEN_TICKS (CANARY_SHADOW_REOPEN_MS / TICK_MS)

static sup_shared_t *g_sh;
static int g_chid = -1;
static pthread_t g_thr;
static canary_shm_t *g_shm;
static canary_eval_metrics_t em; /* private copy, published on every wake-up */
static cp_params_t g_cp;
static uint64_t g_rng = 0x5eed2026c0ffee01ULL;
static uint32_t g_seq;
static uint64_t g_now;               /* latest supervisor tick seen */
static int g_shadow = -1;            /* slot of the shadow, -1 none */
static double g_shadow_u_prev;
static double g_shadow_usafe_prev;
static uint64_t g_shadow_last_tick;
static int g_shadow_have_prev;
static int g_shadow_late; /* consecutive late live checks (V1 blame debounce) */
static uint64_t g_last_rollout_tick;
static uint32_t g_job_seen;
static uint64_t g_last_open_try[SUP_SLOTS];
static uint64_t g_last_ham_try[SUP_SLOTS];
#define HAM_RETRY_TICKS 100 /* re-try arming the HAM-2 notification once per second */

static void ev(uint16_t type, uint16_t rule, uint32_t bits, double value, const char *ver)
{
    canary_event_push(&em.events, g_now, type, rule, bits, value, ver);
    /* hand it to the main thread for the black box (it is the only writer) */
    uint32_t w = atomic_load_explicit(&g_sh->evq_w, memory_order_relaxed);
    if (w - atomic_load_explicit(&g_sh->evq_r, memory_order_acquire) < EVQ_N) {
        g_sh->evq[w % EVQ_N] = em.events.ev[(em.events.count - 1) % CANARY_EV_N];
        atomic_store_explicit(&g_sh->evq_w, w + 1, memory_order_release);
    } else {
        atomic_fetch_add(&g_sh->evq_dropped, 1);
    }
}

/* Review R1: TimerTimeout() does not release a REPLY-blocked client when the
 * server's channel has _NTO_CHF_UNBLOCK, which any (unprivileged) instance can
 * set. While this thread waits on slot <slot> it says so; the main thread asks
 * model_mgr to kill an instance that holds it past EVAL_AI_WDOG_NS, and the
 * kill releases the call (ESRCH). */
static void wd_enter(int slot)
{
    atomic_store(&g_sh->eval_ai_since_ns, rt_now_ns());
    atomic_store(&g_sh->eval_ai_slot, slot);
}

static void wd_leave(void)
{
    atomic_store(&g_sh->eval_ai_slot, -1);
}

static int ask_ai(int slot, int coid, const double x[4], uint16_t flags, double *u)
{
    if (coid == -1) return ENOTCONN;
    canary_ctrl_req_t req;
    req.type = CANARY_MSG_CTRL_REQ;
    req.flags = flags;
    req.seq = ++g_seq;
    memcpy(req.x, x, sizeof req.x);
    canary_ctrl_rep_t rep;
    wd_enter(slot);
    long r = ipc_send_deadline(coid, &req, sizeof req, &rep, sizeof rep, CANARY_TIMING_D_AI_NS);
    int e = errno;
    wd_leave();
    if (r == -1) return e;
    if (rep.seq != req.seq || rep.status != 0) return EBADMSG;
    *u = rep.u;
    return 0;
}

static void tasks_purge(int slot);

static void slot_close_free(int i)
{
    slot_t *s = &g_sh->slots[i];
    tasks_purge(i);
    ham_notify_detach(i);
    int c = atomic_exchange(&s->coid, -1);
    if (c != -1) name_close(c);
    c = atomic_exchange(&s->stale_coid, -1);
    if (c != -1) name_close(c);
    atomic_store(&s->ham_armed, 0);
    atomic_store(&s->dead, 0);
    atomic_store(&s->in_use, 0);
}

static int slot_alloc(const char *ver)
{
    for (int i = 0; i < SUP_SLOTS; i++) {
        int expect = 0;
        slot_t *s = &g_sh->slots[i];
        if (atomic_compare_exchange_strong(&s->in_use, &expect, 1)) {
            char v[CANARY_VER_LEN];
            ver_copy(v, ver);
            memcpy(s->ver, v, sizeof v);
            snprintf(s->name, sizeof s->name, "%s%s", CANARY_NAME_AI_PREFIX, v);
            atomic_store(&s->coid, -1);
            atomic_store(&s->stale_coid, -1);
            atomic_store(&s->dead, 0);
            atomic_store(&s->ham_armed, 0);
            atomic_store(&s->pid, -1);
            return i;
        }
    }
    return -1;
}

static void housekeeping(void)
{
    for (int i = 0; i < SUP_SLOTS; i++) {
        slot_t *s = &g_sh->slots[i];
        if (!atomic_load(&s->in_use)) continue;
        if (atomic_load(&s->dead)) {
            LOGI("eval: slot %d (%s) released", i, s->ver);
            slot_close_free(i);
            continue;
        }
        int c = atomic_exchange(&s->stale_coid, -1);
        if (c != -1) name_close(c);
        if (i == g_shadow) continue; /* a shadow that loses its instance is rejected instead */
        if (atomic_load(&s->coid) == -1 && g_now - g_last_open_try[i] >= REOPEN_TICKS) {
            g_last_open_try[i] = g_now;
            c = name_open(s->name, 0);
            if (c != -1) {
                atomic_store(&s->coid, c);
                atomic_store(&s->pid, ipc_coid_pid(c));
                em.reopens++;
                atomic_store(&s->ham_armed, 0); /* a restarted instance is a new HAM entity */
                ev(CANARY_EV_RECONNECT, 0, 0, 0.0, s->ver);
                LOGI("eval: re-opened %s (SUP-8)", s->name);
            }
        }
        if (!atomic_load(&s->ham_armed) && atomic_load(&s->coid) != -1 && g_now - g_last_ham_try[i] >= HAM_RETRY_TICKS) {
            g_last_ham_try[i] = g_now;
            if (ham_notify_attach(i, s->ver, g_chid, EVAL_PULSE_HAM) == 0) atomic_store(&s->ham_armed, 1);
        }
    }
}

static void shadow_drop(void)
{
    if (g_shadow < 0) return;
    slot_close_free(g_shadow);
    g_shadow = -1;
}

static void shadow_reject(int rule, uint32_t bits, double value, const char *why)
{
    const char *ver = g_sh->slots[g_shadow].ver;
    em.shadow_state = CANARY_SHADOW_REJECTED;
    em.reject_rule = (uint32_t)rule;
    em.reject_bits = bits;
    ev(CANARY_EV_REJECT, (uint16_t)rule, bits, value, ver);
    LOGW("eval: shadow %s REJECTED (%s, rule %d, bits 0x%x, %.3f) at tick %llu", ver, why, rule, bits, value,
         (unsigned long long)g_now);
    shadow_drop();
}

static void shadow_take_request(void)
{
    if (!atomic_load_explicit(&g_sh->req_shadow, memory_order_acquire)) return;
    char ver[CANARY_VER_LEN];
    memcpy(ver, g_sh->req_ver, sizeof ver);
    ver[CANARY_VER_LEN - 1] = '\0';
    atomic_store(&g_sh->req_shadow, 0);

    if (g_shadow >= 0) {
        LOGI("eval: shadow %s replaced by %s", g_sh->slots[g_shadow].ver, ver);
        shadow_drop();
    }
    int i = slot_alloc(ver);
    if (i < 0) {
        LOGE("eval: no free slot for %s", ver);
        return;
    }
    int c = name_open(g_sh->slots[i].name, 0);
    if (c == -1) {
        LOGE("eval: cannot open %s: %s", g_sh->slots[i].name, strerror(errno));
        ev(CANARY_EV_REJECT, CANARY_REJECT_LOST, (uint32_t)errno, 0.0, ver);
        slot_close_free(i);
        return;
    }
    atomic_store(&g_sh->slots[i].coid, c);
    atomic_store(&g_sh->slots[i].pid, ipc_coid_pid(c));
    g_shadow = i;
    ver_copy(em.shadow_ver, ver);
    em.shadow_state = CANARY_SHADOW_EVAL;
    em.reject_rule = em.reject_bits = 0;
    em.window_start_tick = g_now;
    em.live_n = 0;
    memset(em.live_viol, 0, sizeof em.live_viol);
    memset(em.guilty, 0, sizeof em.guilty);
    em.rollouts_n = em.rollouts_ok = em.rollouts_inconclusive = 0;
    g_shadow_have_prev = 0;
    g_shadow_late = 0;
    g_last_rollout_tick = g_now;
    ev(CANARY_EV_SHADOW, 0, 0, 0.0, ver);
    LOGI("eval: %s in SHADOW_EVAL at tick %llu", ver, (unsigned long long)g_now);
}

/*
 * Twin work is split in bounded chunks: at most eval_steps_per_tick AI calls
 * per wake-up (one tick), so a 200-step rollout is spread over ~10 ticks
 * instead of a burst of ~50 ms of CPU (measured on QEMU) that also delays the
 * active model's replies. Tasks run in FIFO order; verdicts go first.
 */
enum { TASK_ROLLOUT = 1, TASK_VERDICT = 2, TASK_STRESS = 3 };

static int g_stress = -1; /* slot of the stress target (supervisor -X), -1 none */

typedef struct {
    int kind;
    int slot;
    int is_active; /* TASK_VERDICT: judging the active model (else the shadow) */
    int k, steps;
    double x[4], x0[4];
    uint64_t job_tick, t0_ns;
} task_t;

#define TASKQ 4
static task_t g_q[TASKQ];
static int g_qn;

static void tasks_purge(int slot)
{
    int n = 0;
    for (int i = 0; i < g_qn; i++)
        if (g_q[i].slot != slot) g_q[n++] = g_q[i];
    g_qn = n;
}

static void task_pop(void)
{
    for (int i = 1; i < g_qn; i++) g_q[i - 1] = g_q[i];
    if (g_qn > 0) g_qn--;
}

static void verdict_done(task_t *tk, int ai_result)
{
    slot_t *s = &g_sh->slots[tk->slot];
    int v;
    if (ai_result < 0) {
        v = VERDICT_INCONCLUSIVE;
    } else {
        int safe = rules_rollout_recovers(&g_cp, tk->x0, CANARY_SHADOW_VERDICT_STEPS, rules_lqr_ctl, NULL);
        v = !safe ? VERDICT_INCIDENT : (ai_result ? VERDICT_NOT_GUILTY : VERDICT_GUILTY);
    }
    if (tk->is_active) em.verdicts_active[v]++;
    else em.verdicts_shadow[v]++;
    ver_copy(em.last_verdict_ver, s->ver);
    em.last_verdict = (uint32_t)v;
    em.last_verdict_v = rules_V(tk->x0);
    em.last_verdict_tick = g_now;
    em.last_verdict_ticks = (uint32_t)(g_now - tk->job_tick);
    ev(CANARY_EV_VERDICT, RULE_C, (uint32_t)v, em.last_verdict_v, s->ver);
    static const char *names[] = {"NOT GUILTY", "GUILTY", "INCIDENT (ctrl_safe fails too)", "INCONCLUSIVE"};
    LOGI("eval: rule (c) %s %s: %s, V(x0)=%.1f, excursion tick %llu, verdict +%u ticks", tk->is_active ? "active" : "shadow",
         s->ver, names[v & 3], em.last_verdict_v, (unsigned long long)tk->job_tick, em.last_verdict_ticks);
    if (v != VERDICT_GUILTY) return;
    if (tk->is_active) {
        atomic_store(&g_sh->guilty_c_tick, tk->job_tick); /* before the slot: main reads the slot first */
        atomic_store(&g_sh->guilty_c_slot, tk->slot);
    } else if (tk->slot == g_shadow) {
        em.guilty[RULE_C]++;
        shadow_reject(RULE_C, 0, em.last_verdict_v, "rule (c)");
    } else {
        /* the shadow was replaced or rejected meanwhile: nothing to act on (MISRA 15.7) */
    }
}

static void rollout_done(task_t *tk, int r, int err)
{
    uint64_t dt = rt_now_ns() - tk->t0_ns;
    if (dt > em.rollout_max_ns) em.rollout_max_ns = dt;
    if (r < 0) {
        em.rollouts_inconclusive++;
        if ((err == ESRCH || err == EBADF) && tk->slot == g_shadow)
            shadow_reject(CANARY_REJECT_LOST, (uint32_t)err, 0.0, "instance lost");
        return;
    }
    em.rollouts_n++;
    em.rollouts_ok += (uint64_t)r;
}

/* Run the head task for at most *budget AI calls. */
static void task_run(int *budget)
{
    atomic_store(&g_sh->twin_busy, g_qn > 0);
    while (g_qn > 0 && *budget > 0) {
        task_t *tk = &g_q[0];
        slot_t *s = &g_sh->slots[tk->slot];
        int alive = atomic_load(&s->in_use) && !atomic_load(&s->dead) &&
                    (tk->is_active || tk->slot == g_shadow || tk->kind == TASK_STRESS);
        if (!alive) {
            task_pop();
            continue;
        }
        int coid = atomic_load(&s->coid);
        int done = 0, result = 0, err = 0;
        while (*budget > 0 && !done) {
            double u;
            (*budget)--;
            err = ask_ai(tk->slot, coid, tk->x, CANARY_CTRL_F_TWIN, &u);
            if (tk->kind == TASK_STRESS) em.stress_calls++;
            if (err) {
                done = 1;
                result = -1;
                break;
            }
            int ok = tk->kind != TASK_VERDICT ? rules_step_env(&g_cp, tk->x, u) : rules_step_limits(&g_cp, tk->x, u);
            tk->k++;
            if (!ok) {
                done = 1;
                result = 0;
            } else if (tk->k >= tk->steps) {
                done = 1;
                result = tk->kind != TASK_VERDICT ? 1 : rules_recovered(tk->x);
            } else {
                /* still inside the horizon: next step (MISRA 15.7) */
            }
        }
        if (!done) return; /* budget exhausted: continue on the next tick */
        task_t fin = *tk;
        task_pop();
        if (fin.kind == TASK_STRESS) em.stress_rollouts++;
        else if (fin.kind == TASK_ROLLOUT) rollout_done(&fin, result, err);
        else verdict_done(&fin, result);
    }
}

static void task_push(int kind, int slot, int is_active, const double x[4], int steps, uint64_t job_tick)
{
    if (g_qn >= TASKQ) return;
    task_t *tk = &g_q[g_qn++];
    tk->kind = kind;
    tk->slot = slot;
    tk->is_active = is_active;
    tk->k = 0;
    tk->steps = steps;
    memcpy(tk->x, x, sizeof tk->x);
    memcpy(tk->x0, x, sizeof tk->x0);
    tk->job_tick = job_tick;
    tk->t0_ns = rt_now_ns();
}

static void take_job(void)
{
    job_t j;
    uint32_t q = sl_read(&g_sh->job_seq, &g_sh->job, &j, sizeof j, 8);
    if (q == 0 || q == g_job_seen) return;
    g_job_seen = q;
    em.verdict_jobs++;
    /* x left E: rollouts from the perturbed real state would be inconclusive
     * anyway; drop pending ones and judge the excursion first */
    int n = 0;
    for (int i = 0; i < g_qn; i++)
        if (g_q[i].kind == TASK_VERDICT) g_q[n++] = g_q[i];
    g_qn = n;
    if (j.active >= 0 && j.active < SUP_SLOTS && atomic_load(&g_sh->slots[j.active].in_use) &&
        !atomic_load(&g_sh->slots[j.active].dead)) {
        task_push(TASK_VERDICT, j.active, 1, j.x, CANARY_SHADOW_VERDICT_STEPS, j.tick);
    }
    if (g_shadow >= 0) task_push(TASK_VERDICT, g_shadow, 0, j.x, CANARY_SHADOW_VERDICT_STEPS, j.tick);
}

static void shadow_live(const tickdata_t *td, int *budget)
{
    if (g_shadow < 0 || td->tick == g_shadow_last_tick) return;
    int coid = atomic_load(&g_sh->slots[g_shadow].coid);
    double u = NAN;
    (*budget)--;
    uint64_t t0 = rt_now_ns();
    int e = ask_ai(g_shadow, coid, td->x, 0, &u);
    uint64_t rtt = rt_now_ns() - t0;
    if (e == ESRCH || e == EBADF) {
        shadow_reject(CANARY_REJECT_LOST, (uint32_t)e, 0.0, "instance lost");
        return;
    }
    g_shadow_late = (e == ETIMEDOUT) ? g_shadow_late + 1 : 0;
    /* platform fault: the main loop was late in this tick, or this thread got
     * the CPU back from the shadow's deadline more than platform_late_us late */
    int platform = td->platform_fault ||
                   (e == ETIMEDOUT && rtt > (uint64_t)CANARY_TIMING_D_AI_NS + CANARY_PLATFORM_LATE_US * 1000ULL);
    /* V3 on the shadow's own command sequence vs the LQR's, only across consecutive ticks */
    int consecutive = g_shadow_have_prev && g_shadow_last_tick + 1 == td->tick;
    double up = consecutive ? g_shadow_u_prev : u;
    double usp = consecutive ? g_shadow_usafe_prev : td->u_safe;
    rules_in_t rin = {e, g_shadow_late, platform, u, up, td->u_safe, usp, td->x, consecutive ? g_shadow_u_prev : NAN};
    rules_check_t chk = rules_check(&g_cp, &rin);
    g_shadow_last_tick = td->tick;
    g_shadow_have_prev = (e == 0 && isfinite(u));
    if (g_shadow_have_prev) g_shadow_u_prev = u;
    g_shadow_usafe_prev = td->u_safe;
    union {
        double d;
        uint64_t b;
    } ub = {.d = u};
    atomic_store(&g_sh->u_shadow_bits, ub.b);
    em.u_shadow = u;
    em.live_n++;
    if (platform && chk.viol) em.platform_faults++;
    for (int b = 0; b < 5; b++)
        if (chk.viol & (1U << (unsigned)b)) em.live_viol[b]++;
    if (chk.guilty) {
        em.guilty[chk.rule]++;
        shadow_reject(chk.rule, chk.guilty, u, chk.rule == RULE_A ? "rule (a)" : "rule (b)");
    }
}

static void shadow_schedule_rollout(const tickdata_t *td)
{
    if (g_shadow < 0 || td->tick - g_last_rollout_tick < ROLLOUT_PERIOD_TICKS) return;
    for (int i = 0; i < g_qn; i++)
        if (g_q[i].kind == TASK_ROLLOUT) return; /* the previous one is still running */
    g_last_rollout_tick = td->tick;
    double x0[4];
    if (rules_perturbed_start(&g_rng, td->x, CANARY_SHADOW_RHO, x0) != 0) {
        em.rollouts_inconclusive++; /* the real state is at (or beyond) the edge of E */
        return;
    }
    task_push(TASK_ROLLOUT, g_shadow, 0, x0, CANARY_SHADOW_ROLLOUT_STEPS, td->tick);
}

static void shadow_criterion(const tickdata_t *td)
{
    if (g_shadow < 0 || g_now - em.window_start_tick < W_EVAL_TICKS) return;
    if (em.rollouts_n < CANARY_SHADOW_N_MIN) return; /* keep collecting */
    /* Review R2: never promote while the active model is on probation. The
     * promotion would make it the standby and drop the last proven model, and
     * a later rollback would restore it as STABLE without its probation. The
     * shadow keeps being evaluated and is promoted once the active is STABLE. */
    if (td == NULL || td->life == CANARY_LIFE_PROBATION) return;
    /* Review R4: not while its own rule (c) verdict is pending, nor outside E */
    if (!td->in_env) return;
    for (int i = 0; i < g_qn; i++)
        if (g_q[i].kind == TASK_VERDICT && g_q[i].slot == g_shadow) return;
    double rate = (double)em.rollouts_ok / (double)em.rollouts_n;
    if (rate < CANARY_SHADOW_R_MIN) {
        shadow_reject(CANARY_REJECT_ROLLOUTS, 0, rate, "twin rollouts");
        return;
    }
    int expect = -1;
    if (!atomic_compare_exchange_strong(&g_sh->promote_slot, &expect, g_shadow)) return; /* main busy: retry */
    em.shadow_state = CANARY_SHADOW_PROMOTED;
    LOGI("eval: shadow %s passed (rollouts %llu/%llu, live %llu, no guilty violation) -> promote",
         g_sh->slots[g_shadow].ver, (unsigned long long)em.rollouts_ok, (unsigned long long)em.rollouts_n,
         (unsigned long long)em.live_n);
    g_shadow = -1; /* the main thread owns the slot from now on */
}

/*
 * Experiment (supervisor -X <ver>): keep one twin rollout running at all times
 * on canary/ai/<ver>, within the usual per-tick budget. With <ver> = the active
 * model, the twin shares the instance (and connection) with the 10 ms loop;
 * with another version, only the CPU at prio 20. Results are discarded.
 */
static void stress(const tickdata_t *td)
{
    if (!g_sh->stress_ver[0]) return;
    if (g_stress < 0) {
        if (td->active >= 0 && strcmp(g_sh->slots[td->active].ver, g_sh->stress_ver) == 0) {
            g_stress = td->active;
        } else {
            int i = slot_alloc(g_sh->stress_ver);
            if (i < 0) return;
            int c = name_open(g_sh->slots[i].name, 0);
            if (c == -1) {
                slot_close_free(i);
                return;
            }
            atomic_store(&g_sh->slots[i].coid, c);
            g_stress = i;
        }
        ver_copy(em.stress_ver, g_sh->stress_ver);
        LOGW("eval: STRESS experiment: twin rollouts in a loop on %s (slot %d, %s)", g_sh->stress_ver, g_stress,
             g_stress == td->active ? "the active instance" : "another instance");
    }
    for (int i = 0; i < g_qn; i++)
        if (g_q[i].kind == TASK_STRESS) return;
    double x0[4];
    if (rules_perturbed_start(&g_rng, td->x, CANARY_SHADOW_RHO, x0) != 0) return;
    task_push(TASK_STRESS, g_stress, 0, x0, CANARY_SHADOW_ROLLOUT_STEPS, td->tick);
}

static void publish(void)
{
    atomic_store(&g_sh->shadow_pub, g_shadow);
    em.tick = g_now;
    canary_seq_write_begin(g_shm);
    g_shm->u.eval = em;
    canary_seq_write_end(g_shm);
}

static void step(void)
{
    tickdata_t td;
    int have = sl_read(&g_sh->tick_seq, &g_sh->tick, &td, sizeof td, 8) != 0;
    if (have) g_now = td.tick;
    housekeeping();
    shadow_take_request();
    take_job();
    int budget = CANARY_SHADOW_EVAL_STEPS_PER_TICK;
    if (have) {
        shadow_live(&td, &budget);
        if (g_shadow >= 0 && td.in_env) shadow_schedule_rollout(&td);
        stress(&td);
    }
    task_run(&budget);
    atomic_store(&g_sh->twin_busy, 0);
    shadow_criterion(have ? &td : NULL);
    publish();
}

static void *eval_thread(void *arg)
{
    (void)arg;
    int r = rt_set_runmask(g_sh->runmask);
    if (r != 0) LOGE("eval: runmask 0x%llx: %s", (unsigned long long)g_sh->runmask, strerror(r));
    while (!atomic_load(&g_sh->stop)) {
        atomic_store(&g_sh->eval_waiting, 1);
        struct _pulse p;
        if (MsgReceivePulse(g_chid, &p, sizeof p, NULL) == -1) continue;
        if (p.code == EVAL_PULSE_STOP && atomic_load(&g_sh->stop)) break;
        if (p.code == EVAL_PULSE_HAM) {
            int slot = p.value.sival_int & 0xff, kind = p.value.sival_int >> 8;
            em.ham_events++;
            if (slot >= 0 && slot < SUP_SLOTS && atomic_load(&g_sh->slots[slot].in_use)) {
                slot_t *s = &g_sh->slots[slot];
                ev(CANARY_EV_HAM, 0, (uint32_t)kind, 0.0, s->ver);
                LOGW("eval: HAM-2: %s %s at tick %llu", s->ver, kind == 1 ? "died" : "missed its heartbeat",
                     (unsigned long long)g_now);
                if (kind == 1) atomic_store(&s->ham_armed, 0); /* re-arm on the restarted instance */
                if (kind == 1 && slot == g_shadow) shadow_reject(CANARY_REJECT_LOST, 0, 0.0, "HAM: instance died");
            }
        }
        step();
    }
    return NULL;
}

int eval_start(sup_shared_t *sh)
{
    g_sh = sh;
    cp_params_default(&g_cp);
    for (int i = 0; i < SUP_SLOTS; i++) g_last_open_try[i] = 0;
    atomic_store(&sh->eval_ai_slot, -1);
    g_chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY);
    if (g_chid == -1) return -1;
    sh->eval_coid = ConnectAttach(0, 0, g_chid, _NTO_SIDE_CHANNEL, 0);
    if (sh->eval_coid == -1) return -1;
    g_shm = ipc_shm_create(CANARY_SHM_EVAL);
    if (g_shm == NULL) return -1;
    memset(&g_shm->u.eval, 0, sizeof g_shm->u.eval);
    ham_notify_init();

    pthread_attr_t a;
    struct sched_param sp = {.sched_priority = CANARY_PRIO_SUPERVISOR_EVAL};
    pthread_attr_init(&a);
    pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&a, SCHED_FIFO);
    pthread_attr_setschedparam(&a, &sp);
    int r = pthread_create(&g_thr, &a, eval_thread, NULL);
    pthread_attr_destroy(&a);
    if (r != 0) {
        errno = r;
        return -1;
    }
    pthread_setname_np(g_thr, "eval");
    return 0;
}

void eval_stop(sup_shared_t *sh)
{
    atomic_store(&sh->stop, 1);
    MsgSendPulse(sh->eval_coid, CANARY_PRIO_SUPERVISOR_EVAL, EVAL_PULSE_STOP, 0);
    pthread_join(g_thr, NULL);
    ham_notify_fini();
}
