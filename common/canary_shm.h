/*
 * canary_shm.h - shared-memory layouts and a bounded seqlock.
 *
 * Writers are single (plant_sim for the plant state, supervisor for its
 * metrics). Readers never block the writer: they copy and retry while a
 * write is in progress, with a bounded number of attempts so the reader's
 * loop stays bounded too (real-time hygiene).
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef CANARY_SHM_H
#define CANARY_SHM_H

#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#define CANARY_SHM_MAGIC 0x43534d31u /* "CSM1" */

/* plant state flags */
#define CANARY_PLANT_F_STALE   0x0001u /* no command for > stale_ns: u forced to 0 */
#define CANARY_PLANT_F_CRASHED 0x0002u /* physical limit exceeded, frozen */
#define CANARY_PLANT_F_KICK    0x0004u /* a kick impulse is being applied */

typedef struct {
    uint64_t tick;      /* plant ticks since start */
    uint64_t t_ns;      /* CLOCK_MONOTONIC at publication */
    double x[4];        /* [x, x_dot, theta, theta_dot] */
    double u_cmd;       /* last commanded force (after staleness check) */
    double u_kick;      /* disturbance force currently applied */
    uint32_t flags;     /* CANARY_PLANT_F_* */
    uint32_t cmd_seq;   /* seq of the last command received */
    uint64_t cmd_count; /* commands received */
    uint64_t stale_ticks;
    uint64_t kick_count; /* kicks received so far (dashboard: one KICK event per new value) */
    uint64_t kick_tick;  /* plant tick the last kick started */
    double kick_force;   /* force of the last kick, N */
} canary_plant_state_t;

#define CANARY_VER_LEN 16 /* model version string, e.g. "v2", NUL-terminated */

/* Lifecycle of the active model (section 4.6). */
enum canary_life {
    CANARY_LIFE_NONE = 0,      /* no AI model: ctrl_safe only */
    CANARY_LIFE_STABLE = 1,    /* passed probation (or the start-up model) */
    CANARY_LIFE_PROBATION = 2, /* promoted less than T_prob ago: a guilty violation rolls back */
};

/* State of the model in shadow. */
enum canary_shadow_state {
    CANARY_SHADOW_NONE = 0,
    CANARY_SHADOW_EVAL = 1,     /* being evaluated */
    CANARY_SHADOW_PROMOTED = 2, /* handed to the main loop as the new active */
    CANARY_SHADOW_REJECTED = 3,
};

/* Why a shadow was rejected (canary_eval_metrics_t.reject_rule). */
#define CANARY_REJECT_ROLLOUTS 4 /* twin rollout success rate < r_min */
#define CANARY_REJECT_LOST     5 /* the instance went away during the evaluation */

/* Events (status page, dashboard, black box). Fixed-size, written without
 * formatting inside the loops; readers format them. */
enum canary_event_type {
    CANARY_EV_NONE = 0,
    CANARY_EV_SAFE,      /* AI -> SAFE. bits: CANARY_V_* (incl. OUTSIDE), rule: blame rule or 0 */
    CANARY_EV_RECOVER,   /* SAFE -> AI after the recovery hysteresis */
    CANARY_EV_EXCURSION, /* x left E. value: V(x) */
    CANARY_EV_VERDICT,   /* rule (c) verdict. bits: enum rules_verdict, value: V(x0), ver: judged model */
    CANARY_EV_PROMOTE,   /* ver promoted, probation starts */
    CANARY_EV_STABLE,    /* ver passed probation */
    CANARY_EV_ROLLBACK,  /* ver rolled back. rule: a/b/c or 0 = manual, bits: guilty bits */
    CANARY_EV_SHADOW,    /* ver deployed in shadow */
    CANARY_EV_REJECT,    /* shadow ver rejected. rule: a/b/c/CANARY_REJECT_*, bits, value: rollout rate */
    CANARY_EV_LOST,      /* connection to ver lost (errno in bits) */
    CANARY_EV_RECONNECT, /* connection to ver re-opened (SUP-8) */
    CANARY_EV_HAM,       /* HAM notified that ver died (bits 1) or missed its heartbeat (bits 2) (HAM-2) */
    CANARY_EV_HANG,      /* ver hung: ham.hang_kill_v1 blamed timeouts in a row; model_mgr kills it. bits: pid */
};

typedef struct {
    uint64_t tick; /* supervisor tick */
    uint16_t type; /* enum canary_event_type */
    uint16_t rule;
    uint32_t bits;
    double value;
    char ver[CANARY_VER_LEN];
} canary_event_t;

#define CANARY_EV_N 16
typedef struct {
    uint32_t count; /* events written so far; the last is ev[(count - 1) % CANARY_EV_N] */
    uint32_t reserved;
    canary_event_t ev[CANARY_EV_N];
} canary_events_t;

static inline void canary_event_push(canary_events_t *e, uint64_t tick, uint16_t type, uint16_t rule,
                                     uint32_t bits, double value, const char *ver)
{
    canary_event_t *ev = &e->ev[e->count % CANARY_EV_N];
    ev->tick = tick;
    ev->type = type;
    ev->rule = rule;
    ev->bits = bits;
    ev->value = value;
    memset(ev->ver, 0, sizeof ev->ver);
    if (ver) {
        for (int i = 0; i < CANARY_VER_LEN - 1 && ver[i]; i++) ev->ver[i] = ver[i];
    }
    e->count++;
}

/* SUP-7: round-trip histograms with fine bins, so readers (status,
 * telemetry) can compute p50/p99 outside the 10 ms loop: 10 us bins up to
 * 1 ms, 50 us bins up to 3 ms, one overflow bin. O(1) per sample. */
#define CANARY_RTT_BINS 141
enum { CANARY_RTT_SAFE = 0, CANARY_RTT_AI = 1, CANARY_RTT_ACT = 2 };
static inline int canary_rtt_bin(uint64_t ns)
{
    uint64_t us = ns / 1000u;
    if (us < 1000u) return (int)(us / 10u);
    if (us < 3000u) return 100 + (int)((us - 1000u) / 50u);
    return CANARY_RTT_BINS - 1;
}
/* upper edge of bin b in us (the overflow bin reports 3000) */
static inline uint32_t canary_rtt_bin_hi_us(int b)
{
    if (b < 100) return (uint32_t)(b + 1) * 10u;
    if (b < CANARY_RTT_BINS - 1) return 1000u + (uint32_t)(b - 99) * 50u;
    return 3000u;
}
/* percentile (per mille, e.g. 500, 990) of a histogram, as a bin's upper edge in us; 0 if empty */
static inline uint32_t canary_rtt_pct_us(const uint32_t *h, unsigned per_mille)
{
    uint64_t n = 0, c = 0;
    for (int b = 0; b < CANARY_RTT_BINS; b++) n += h[b];
    if (n == 0) return 0;
    const uint64_t want = (n * per_mille + 999u) / 1000u;
    for (int b = 0; b < CANARY_RTT_BINS; b++) {
        c += h[b];
        if (c >= want) return canary_rtt_bin_hi_us(b);
    }
    return canary_rtt_bin_hi_us(CANARY_RTT_BINS - 1);
}

/* Supervisor metrics, written by the 10 ms loop (SUP-1..SUP-6, extended by SUP-7). */
typedef struct {
    uint64_t tick;
    uint64_t t_ns;
    uint32_t mode;          /* enum canary_mode (PROBATION = the AI commands and is on probation) */
    uint32_t last_err_safe; /* errno of the last failed ctrl_safe call */
    double u_safe, u_ai, u_applied;
    uint64_t period_min_ns, period_max_ns, period_sum_ns, period_n;
    uint64_t overrun_ticks;   /* period > 1.5 x nominal */
    uint64_t loop_max_ns;     /* worst time from wake-up to end of tick */
    uint64_t safe_rtt_max_ns, act_rtt_max_ns, ai_rtt_max_ns;
    uint64_t miss_safe, miss_act, miss_ai; /* failed or late calls per source */
    uint64_t ai_fallbacks;    /* ticks where the AI output was discarded */
    uint64_t switch_tick;     /* tick of the last AI -> SAFE switch */
    uint64_t stale_state;     /* ticks where the plant state could not be read */
    uint64_t viol[4];         /* AI outputs rejected by rule V1..V4 (section 4.5) */
    uint32_t last_viol;       /* CANARY_V_* bits of the last rejected AI output */
    uint32_t switch_reason;   /* CANARY_V_* bits that caused the last AI -> SAFE switch */
    double v_now;             /* V(x) = x^T P x of the current state */
    uint64_t recover_tick;    /* tick of the last SAFE -> AI recovery */
    uint64_t switches;        /* AI -> SAFE switches */
    /* authority and blame (section 4.5), model lifecycle (4.6) */
    uint32_t in_env;          /* x_k in E */
    uint32_t life;            /* enum canary_life of the active model */
    char active_ver[CANARY_VER_LEN];
    char standby_ver[CANARY_VER_LEN];
    uint64_t prob_start_tick; /* tick the active model was promoted */
    uint64_t outside_ticks;   /* ticks with x_k outside E (ctrl_safe has authority) */
    uint64_t authority_switches; /* AI -> SAFE switches caused only by x_k outside E (not blamed) */
    uint64_t excursions;      /* times x_k left E */
    uint64_t guilty[4];       /* guilty violations of the active model, by rule [1]=a [2]=b [3]=c */
    uint32_t last_guilty;     /* CANARY_V_* bits of the last guilty violation */
    uint32_t last_guilty_rule;
    uint64_t promotions, rollbacks;
    /* platform faults (V1 attribution): ticks where the supervisor itself was
     * late, so nothing was blamed in them */
    uint64_t hang_seq;         /* kill requests so far (model_mgr acts on every new value) */
    uint32_t hang_pid;         /* pid of the hung instance */
    uint32_t hang_streak;      /* current run of blamed V1 timeouts of the active model */
    char hang_ver[CANARY_VER_LEN];
    uint64_t bb_head;          /* black box: records written so far (BB-1) */
    uint64_t bb_cost_max_ns, bb_cost_sum_ns, bb_cost_n; /* per-tick append cost */
    uint64_t bb_evq_dropped;   /* eval events lost (queue full) */
    uint64_t v1_blamed;        /* ticks where a V1 counted against the active model */
    uint64_t ai_rtt_hist[7];   /* active AI RTT < 0.1, < 0.25, < 0.5, < 1, < 2, < 3 ms, >= 3 ms (timeouts) */
    uint64_t platform_faults;  /* ticks marked as platform fault */
    uint64_t platform_wake;    /* ... because the tick woke > platform_late_us late */
    uint64_t platform_timeout; /* ... because the AI deadline fired > platform_late_us late */
    uint64_t wake_late_max_ns; /* worst wake-up lateness against the timer schedule */
    uint64_t wake_late_hist[6]; /* lateness < 0.25, < 0.5, < 1, < 2, < 5, >= 5 ms */
    uint64_t ai_caller_busy;   /* ticks the active AI's caller thread was still blocked on an earlier request (V1, no send) */
    /* SUP-7 */
    uint32_t rtt_hist[3][CANARY_RTT_BINS]; /* [CANARY_RTT_SAFE|AI|ACT]: answered calls only */
    uint64_t sw_measured;      /* AI -> SAFE switches whose u_safe the actuator acknowledged */
    uint32_t sw_det_us_last, sw_det_us_max;   /* detection (the loop decides SAFE) -> actuator ack of u_safe */
    uint32_t sw_tick_us_last, sw_tick_us_max; /* tick wake-up -> actuator ack of u_safe (incl. waiting for the AI) */
    uint32_t sw_ticks_last, sw_ticks_max;     /* ticks from detection to the acknowledged u_safe (0: same tick) */
    canary_events_t events;
} canary_sup_metrics_t;

/* Shadow evaluation metrics, written by the supervisor's eval thread (SUP-5). */
typedef struct {
    uint64_t tick;            /* last supervisor tick the eval thread saw */
    char shadow_ver[CANARY_VER_LEN];
    uint32_t shadow_state;    /* enum canary_shadow_state */
    uint32_t reject_rule;     /* 1..3 = a/b/c, CANARY_REJECT_* */
    uint32_t reject_bits;
    uint32_t reserved;
    uint64_t window_start_tick;
    uint64_t live_n;          /* live checks of u_shadow on the real state */
    double u_shadow;          /* last live u_shadow (NaN: no shadow or no answer) */
    uint64_t live_viol[5];    /* V1..V4 and OUTSIDE seen in the live checks (guilty or not) */
    uint64_t guilty[4];       /* guilty violations of the shadow, by rule */
    uint64_t rollouts_n, rollouts_ok, rollouts_inconclusive;
    uint64_t rollout_max_ns;  /* worst wall time of one twin rollout */
    uint64_t verdict_jobs;    /* excursions judged with rule (c) */
    uint64_t verdicts_active[4], verdicts_shadow[4]; /* by enum rules_verdict */
    char last_verdict_ver[CANARY_VER_LEN];
    uint32_t last_verdict;    /* enum rules_verdict */
    uint32_t last_verdict_ticks; /* excursion tick -> verdict, in supervisor ticks */
    double last_verdict_v;    /* V(x0) of the judged excursion */
    uint64_t last_verdict_tick;
    uint64_t reopens;         /* AI connections re-opened (SUP-8) */
    uint64_t ham_events;      /* HAM notifications (HAM-2) */
    uint64_t platform_faults; /* shadow live checks not blamed: platform fault */
    char stress_ver[CANARY_VER_LEN]; /* stress mode (supervisor -X): twin rollouts in a loop on this model */
    uint64_t stress_rollouts, stress_calls;
    canary_events_t events;
} canary_eval_metrics_t;

/* Validation rules (bits), see docs/ARCHITECTURE.md; same values as RULES_V_* in rules.h. */
#define CANARY_V_DEADLINE 0x1u  /* V1: no valid reply within D_ai */
#define CANARY_V_RANGE    0x2u  /* V2: NaN/inf or |u| > u_max */
#define CANARY_V_RATE     0x4u  /* V3: |u - u_prev_applied| > du_max */
#define CANARY_V_ENVELOPE 0x8u  /* V4: one-step prediction leaves the envelope */
#define CANARY_V_OUTSIDE  0x10u /* authority: x_k outside E (ctrl_safe commands, not a violation) */

typedef struct {
    uint32_t magic;
    _Atomic uint32_t seq;
    union {
        canary_plant_state_t plant;
        canary_sup_metrics_t sup;
        canary_eval_metrics_t eval;
    } u;
} canary_shm_t;

static inline void canary_seq_write_begin(canary_shm_t *s)
{
    atomic_fetch_add_explicit(&s->seq, 1u, memory_order_relaxed); /* odd: writing */
    atomic_thread_fence(memory_order_release);
}

static inline void canary_seq_write_end(canary_shm_t *s)
{
    atomic_thread_fence(memory_order_release);
    atomic_fetch_add_explicit(&s->seq, 1u, memory_order_relaxed); /* even: stable */
}

/* Copy `len` bytes of the payload into dst. Returns 0 on a consistent copy,
 * -1 if no consistent snapshot was obtained in `max_tries` attempts. */
static inline int canary_seq_read(const canary_shm_t *s, void *dst, size_t len, int max_tries)
{
    for (int i = 0; i < max_tries; i++) {
        uint32_t a = atomic_load_explicit((_Atomic uint32_t *)&s->seq, memory_order_acquire);
        if (a & 1u) {
            continue;
        }
        memcpy(dst, (const void *)&s->u, len);
        atomic_thread_fence(memory_order_acquire);
        uint32_t b = atomic_load_explicit((_Atomic uint32_t *)&s->seq, memory_order_relaxed);
        if (a == b) {
            return 0;
        }
    }
    return -1;
}

#endif /* CANARY_SHM_H */
