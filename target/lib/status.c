/*
 * status.c - see status.h. Not used inside any real-time loop.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include "status.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "canary_msg.h"
#include "canary_shm.h"
#include "ipc.h"
#include "params.h"

typedef struct {
    char *buf;
    size_t n, len;
} out_t;

static void put(out_t *o, const char *fmt, ...)
{
    if (o->len + 1 >= o->n) return;
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(o->buf + o->len, o->n - o->len, fmt, ap);
    va_end(ap);
    if (k > 0) o->len += (size_t)k < o->n - o->len ? (size_t)k : o->n - o->len - 1;
}

const char *status_mode_name(unsigned mode)
{
    switch (mode) {
    case CANARY_MODE_AI: return "AI";
    case CANARY_MODE_SAFE: return "SAFE";
    case CANARY_MODE_PROBATION: return "PROBATION";
    case CANARY_MODE_ESTOP: return "ESTOP";
    default: return "?";
    }
}

static const char *life_name(unsigned l)
{
    return l == CANARY_LIFE_STABLE ? "STABLE" : l == CANARY_LIFE_PROBATION ? "PROBATION" : "-";
}

static const char *shadow_name(unsigned s)
{
    switch (s) {
    case CANARY_SHADOW_EVAL: return "SHADOW_EVAL";
    case CANARY_SHADOW_PROMOTED: return "PROMOTED";
    case CANARY_SHADOW_REJECTED: return "REJECTED";
    default: return "-";
    }
}

static const char *verdict_name(unsigned v)
{
    static const char *n[] = {"NOT_GUILTY", "GUILTY", "INCIDENT", "INCONCLUSIVE"};
    return v < 4 ? n[v] : "?";
}

static const char *rule_name(unsigned r)
{
    switch (r) {
    case 1: return "a";
    case 2: return "b";
    case 3: return "c";
    case CANARY_REJECT_ROLLOUTS: return "rollouts";
    case CANARY_REJECT_LOST: return "lost";
    default: return "-";
    }
}

static void bits_str(unsigned b, char *s, size_t n)
{
    static const char *names[] = {"V1", "V2", "V3", "V4", "OUTSIDE"};
    s[0] = '\0';
    size_t len = 0;
    for (int i = 0; i < 5; i++) {
        if (b & (1U << (unsigned)i)) len += (size_t)snprintf(s + len, n > len ? n - len : 0, "%s%s", len ? "+" : "", names[i]);
    }
    if (len == 0) snprintf(s, n, "-");
}

static void event_line(out_t *o, const canary_event_t *e)
{
    char b[48];
    const double t = (double)e->tick * (double)CANARY_TIMING_PERIOD_NS / 1e9;
    put(o, "  t=%8.2fs tick %-7llu ", t, (unsigned long long)e->tick);
    switch (e->type) {
    case CANARY_EV_SAFE:
        bits_str(e->bits, b, sizeof b);
        put(o, "SAFE      %-4s %s, %s (V=%.1f)\n", e->ver, b, e->rule ? (e->rule == 1 ? "guilty (a)" : "guilty (b)") : "not blamed", e->value);
        break;
    case CANARY_EV_RECOVER: put(o, "RECOVER   %-4s back to the AI (V=%.1f)\n", e->ver, e->value); break;
    case CANARY_EV_EXCURSION: put(o, "EXCURSION      x left E (V=%.1f), rule (c) job\n", e->value); break;
    case CANARY_EV_VERDICT: put(o, "VERDICT   %-4s rule (c): %s (V(x0)=%.1f)\n", e->ver, verdict_name(e->bits), e->value); break;
    case CANARY_EV_PROMOTE: put(o, "PROMOTE   %-4s probation starts\n", e->ver); break;
    case CANARY_EV_STABLE: put(o, "STABLE    %-4s passed probation\n", e->ver); break;
    case CANARY_EV_ROLLBACK:
        bits_str(e->bits, b, sizeof b);
        put(o, "ROLLBACK  %-4s %s (%s)\n", e->ver, e->rule ? rule_name(e->rule) : "manual", b);
        break;
    case CANARY_EV_SHADOW: put(o, "SHADOW    %-4s evaluation starts\n", e->ver); break;
    case CANARY_EV_REJECT:
        bits_str(e->bits, b, sizeof b);
        put(o, "REJECT    %-4s %s (%s, %.3f)\n", e->ver, rule_name(e->rule), b, e->value);
        break;
    case CANARY_EV_LOST: put(o, "LOST      %-4s errno %u\n", e->ver, e->bits); break;
    case CANARY_EV_RECONNECT: put(o, "RECONNECT %-4s connection re-opened\n", e->ver); break;
    case CANARY_EV_HANG: put(o, "HANG      %-4s pid %u: kill requested\n", e->ver, e->bits); break;
    case CANARY_EV_HAM: put(o, "HAM       %-4s %s (HAM-2 pulse)\n", e->ver, e->bits == 1 ? "died" : "missed its heartbeat"); break;
    default: put(o, "event %u\n", e->type); break;
    }
}

/* Merge the last events of both rings by tick. */
static void events(out_t *o, const canary_events_t *a, const canary_events_t *b, int max)
{
    uint32_t ia = a ? a->count : 0, ib = b ? b->count : 0;
    uint32_t la = a && a->count > CANARY_EV_N ? a->count - CANARY_EV_N : 0;
    uint32_t lb = b && b->count > CANARY_EV_N ? b->count - CANARY_EV_N : 0;
    const canary_event_t *sel[2 * CANARY_EV_N];
    int n = 0;
    while (n < max && (ia > la || ib > lb)) {
        const canary_event_t *ea = ia > la ? &a->ev[(ia - 1) % CANARY_EV_N] : NULL;
        const canary_event_t *eb = ib > lb ? &b->ev[(ib - 1) % CANARY_EV_N] : NULL;
        if (ea && (!eb || ea->tick >= eb->tick)) {
            sel[n++] = ea;
            ia--;
        } else {
            sel[n++] = eb;
            ib--;
        }
    }
    put(o, "events (oldest first):\n");
    for (int i = n - 1; i >= 0; i--) event_line(o, sel[i]);
}

size_t status_format(char *buf, size_t n, int n_events)
{
    out_t o = {buf, n, 0};
    buf[0] = '\0';
    const canary_shm_t *ps = ipc_shm_open_ro(CANARY_SHM_PLANT);
    const canary_shm_t *ss = ipc_shm_open_ro(CANARY_SHM_SUP);
    const canary_shm_t *es = ipc_shm_open_ro(CANARY_SHM_EVAL);
    static canary_plant_state_t p;
    static canary_sup_metrics_t s;
    static canary_eval_metrics_t e;
    int have_s = ss && canary_seq_read(ss, &s, sizeof s, 100) == 0;
    int have_e = es && canary_seq_read(es, &e, sizeof e, 100) == 0;

    if (ps && canary_seq_read(ps, &p, sizeof p, 100) == 0) {
        put(&o, "plant: tick=%llu x=%+.4f xd=%+.4f theta=%+.4f thd=%+.4f u_cmd=%+.3f u_kick=%+.2f flags=%s%s%s%s cmds=%llu stale_ticks=%llu last_kick=%+.2f@%llu\n",
            (unsigned long long)p.tick, p.x[0], p.x[1], p.x[2], p.x[3], p.u_cmd, p.u_kick, p.flags ? "" : "OK",
            (p.flags & CANARY_PLANT_F_STALE) ? "STALE " : "", (p.flags & CANARY_PLANT_F_CRASHED) ? "CRASHED " : "",
            (p.flags & CANARY_PLANT_F_KICK) ? "KICK" : "", (unsigned long long)p.cmd_count,
            (unsigned long long)p.stale_ticks, p.kick_force, (unsigned long long)p.kick_tick);
    } else {
        put(&o, "plant: (no shm %s)\n", CANARY_SHM_PLANT);
    }
    if (have_s) {
        double mean = s.period_n ? (double)s.period_sum_ns / (double)s.period_n / 1e3 : 0.0;
        put(&o, "supervisor: tick=%llu mode=%s active=%s (%s) standby=%s u_safe=%+.3f u_ai=%+.3f u_applied=%+.3f\n",
            (unsigned long long)s.tick, status_mode_name(s.mode), s.active_ver[0] ? s.active_ver : "-",
            life_name(s.life), s.standby_ver[0] ? s.standby_ver : "-", s.u_safe, s.u_ai, s.u_applied);
        if (s.life == CANARY_LIFE_PROBATION) {
            double left = ((double)CANARY_SHADOW_T_PROB_MS / 1e3) -
                          (double)(s.tick - s.prob_start_tick) * (double)CANARY_TIMING_PERIOD_NS / 1e9;
            put(&o, "supervisor: probation %.1f s left\n", left > 0 ? left : 0.0);
        }
        put(&o, "supervisor: period_us mean=%.1f min=%.1f max=%.1f overruns=%llu loop_max_us=%.1f\n", mean,
            (double)s.period_min_ns / 1e3, (double)s.period_max_ns / 1e3, (unsigned long long)s.overrun_ticks, (double)s.loop_max_ns / 1e3);
        put(&o, "supervisor: rtt_max_us safe=%.1f ai=%.1f act=%.1f misses safe=%llu ai=%llu act=%llu ai_fallback_ticks=%llu switch_tick=%llu stale_state=%llu\n",
            (double)s.safe_rtt_max_ns / 1e3, (double)s.ai_rtt_max_ns / 1e3, (double)s.act_rtt_max_ns / 1e3, (unsigned long long)s.miss_safe,
            (unsigned long long)s.miss_ai, (unsigned long long)s.miss_act, (unsigned long long)s.ai_fallbacks,
            (unsigned long long)s.switch_tick, (unsigned long long)s.stale_state);
        put(&o, "supervisor: ai_caller_busy=%llu (ticks the active AI had not returned an earlier request: V1, no send)\n",
            (unsigned long long)s.ai_caller_busy);
        /* SUP-7: p50/p99 from the fine histograms (bin upper edges: 10 us below 1 ms, 50 us up to 3 ms) */
        put(&o, "supervisor: rtt_us p50/p99/max safe=%u/%u/%.0f ai=%u/%u/%.0f act=%u/%u/%.0f\n",
            canary_rtt_pct_us(s.rtt_hist[CANARY_RTT_SAFE], 500), canary_rtt_pct_us(s.rtt_hist[CANARY_RTT_SAFE], 990),
            (double)s.safe_rtt_max_ns / 1e3, canary_rtt_pct_us(s.rtt_hist[CANARY_RTT_AI], 500),
            canary_rtt_pct_us(s.rtt_hist[CANARY_RTT_AI], 990), (double)s.ai_rtt_max_ns / 1e3,
            canary_rtt_pct_us(s.rtt_hist[CANARY_RTT_ACT], 500), canary_rtt_pct_us(s.rtt_hist[CANARY_RTT_ACT], 990),
            (double)s.act_rtt_max_ns / 1e3);
        put(&o, "supervisor: switch detection->u_safe applied: %llu measured, last %u us (%u ticks), max %u us (%u ticks); tick start->u_safe applied last %u us max %u us\n",
            (unsigned long long)s.sw_measured, (unsigned)s.sw_det_us_last, (unsigned)s.sw_ticks_last,
            (unsigned)s.sw_det_us_max, (unsigned)s.sw_ticks_max, (unsigned)s.sw_tick_us_last, (unsigned)s.sw_tick_us_max);
        put(&o, "supervisor: V(x)=%.3f (c_in=%.1f c_max=%.1f c_roa=%.1f) in_E=%u viol V1=%llu V2=%llu V3=%llu V4=%llu last_viol=0x%x switch_reason=0x%x recover_tick=%llu switches=%llu\n",
            s.v_now, CANARY_LQR_C_IN, CANARY_LQR_C_MAX, CANARY_LQR_C_ROA, s.in_env, (unsigned long long)s.viol[0],
            (unsigned long long)s.viol[1], (unsigned long long)s.viol[2], (unsigned long long)s.viol[3], s.last_viol,
            s.switch_reason, (unsigned long long)s.recover_tick, (unsigned long long)s.switches);
        put(&o, "supervisor: authority outside_E_ticks=%llu authority_switches=%llu excursions=%llu guilty a=%llu b=%llu c=%llu promotions=%llu rollbacks=%llu\n",
            (unsigned long long)s.outside_ticks, (unsigned long long)s.authority_switches,
            (unsigned long long)s.excursions, (unsigned long long)s.guilty[1], (unsigned long long)s.guilty[2],
            (unsigned long long)s.guilty[3], (unsigned long long)s.promotions, (unsigned long long)s.rollbacks);
        put(&o, "supervisor: platform_faults=%llu (profile " CANARY_PLATFORM_PROFILE " > %d us: late wake %llu, late deadline %llu) wake_late max=%.1fus hist[<0.25ms %llu <0.5 %llu <1 %llu <2 %llu <5 %llu >=5 %llu]\n",
            (unsigned long long)s.platform_faults, CANARY_PLATFORM_LATE_US, (unsigned long long)s.platform_wake,
            (unsigned long long)s.platform_timeout, (double)s.wake_late_max_ns / 1e3, (unsigned long long)s.wake_late_hist[0],
            (unsigned long long)s.wake_late_hist[1], (unsigned long long)s.wake_late_hist[2],
            (unsigned long long)s.wake_late_hist[3], (unsigned long long)s.wake_late_hist[4],
            (unsigned long long)s.wake_late_hist[5]);
        put(&o, "blackbox: %llu records written, append cost max %.1f us mean %.1f us (%.2f %% of the period), eval events dropped %llu\n",
            (unsigned long long)s.bb_head, (double)s.bb_cost_max_ns / 1e3,
            s.bb_cost_n ? (double)s.bb_cost_sum_ns / (double)s.bb_cost_n / 1e3 : 0.0,
            s.bb_cost_n ? 100.0 * (double)s.bb_cost_sum_ns / (double)s.bb_cost_n / CANARY_TIMING_PERIOD_NS : 0.0,
            (unsigned long long)s.bb_evq_dropped);
        put(&o, "supervisor: v1_blamed=%llu ai_rtt_hist[<0.1ms %llu <0.25 %llu <0.5 %llu <1 %llu <2 %llu <3 %llu timeout %llu]\n",
            (unsigned long long)s.v1_blamed, (unsigned long long)s.ai_rtt_hist[0], (unsigned long long)s.ai_rtt_hist[1],
            (unsigned long long)s.ai_rtt_hist[2], (unsigned long long)s.ai_rtt_hist[3], (unsigned long long)s.ai_rtt_hist[4],
            (unsigned long long)s.ai_rtt_hist[5], (unsigned long long)s.ai_rtt_hist[6]);
    } else {
        put(&o, "supervisor: (no shm %s)\n", CANARY_SHM_SUP);
    }
    if (have_e) {
        double rate = e.rollouts_n ? (double)e.rollouts_ok / (double)e.rollouts_n : 0.0;
        double win = have_s ? (double)(e.tick - e.window_start_tick) * (double)CANARY_TIMING_PERIOD_NS / 1e9 : 0.0;
        put(&o, "shadow: %s %s window=%.1fs live=%llu rollouts=%llu/%llu (%.0f%%, inconclusive %llu, max %.1f ms) guilty a=%llu b=%llu c=%llu",
            e.shadow_ver[0] ? e.shadow_ver : "-", shadow_name(e.shadow_state), e.shadow_state == CANARY_SHADOW_EVAL ? win : 0.0,
            (unsigned long long)e.live_n, (unsigned long long)e.rollouts_ok, (unsigned long long)e.rollouts_n,
            100.0 * rate, (unsigned long long)e.rollouts_inconclusive, (double)e.rollout_max_ns / 1e6,
            (unsigned long long)e.guilty[1], (unsigned long long)e.guilty[2], (unsigned long long)e.guilty[3]);
        if (e.shadow_state == CANARY_SHADOW_REJECTED) put(&o, " reject=%s/0x%x", rule_name(e.reject_rule), e.reject_bits);
        put(&o, "\n");
        put(&o, "eval: verdict_jobs=%llu active[ng=%llu g=%llu inc=%llu ?=%llu] shadow[ng=%llu g=%llu inc=%llu ?=%llu] reopens=%llu ham_events=%llu shadow_platform_faults=%llu",
            (unsigned long long)e.verdict_jobs, (unsigned long long)e.verdicts_active[0],
            (unsigned long long)e.verdicts_active[1], (unsigned long long)e.verdicts_active[2],
            (unsigned long long)e.verdicts_active[3], (unsigned long long)e.verdicts_shadow[0],
            (unsigned long long)e.verdicts_shadow[1], (unsigned long long)e.verdicts_shadow[2],
            (unsigned long long)e.verdicts_shadow[3], (unsigned long long)e.reopens, (unsigned long long)e.ham_events,
            (unsigned long long)e.platform_faults);
        if (e.last_verdict_ver[0]) {
            put(&o, " last=%s %s V(x0)=%.1f +%u ticks", e.last_verdict_ver, verdict_name(e.last_verdict),
                e.last_verdict_v, e.last_verdict_ticks);
        }
        put(&o, "\n");
        if (e.stress_ver[0])
            put(&o, "eval: STRESS on %s: %llu rollouts, %llu twin calls\n", e.stress_ver,
                (unsigned long long)e.stress_rollouts, (unsigned long long)e.stress_calls);
    } else {
        put(&o, "shadow: (no shm %s)\n", CANARY_SHM_EVAL);
    }
    if (n_events > 0 && (have_s || have_e)) events(&o, have_s ? &s.events : NULL, have_e ? &e.events : NULL, n_events);
    if (ps) ipc_shm_close_ro(ps);
    if (ss) ipc_shm_close_ro(ss);
    if (es) ipc_shm_close_ro(es);
    return o.len;
}
