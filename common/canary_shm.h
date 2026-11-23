/*
 * canary_shm.h - shared-memory layouts and a bounded seqlock.
 *
 * Writers are single (plant_sim for the plant state, supervisor for its
 * metrics). Readers never block the writer: they copy and retry while a
 * write is in progress, with a bounded number of attempts so the reader's
 * loop stays bounded too (real-time hygiene).
 *
 * Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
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
} canary_plant_state_t;

/* Supervisor metrics (SUP-1, extended by SUP-7). */
typedef struct {
    uint64_t tick;
    uint64_t t_ns;
    uint32_t mode;          /* enum canary_mode */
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
} canary_sup_metrics_t;

/* Validation rules (bits), section 4.5 of the brief. */
#define CANARY_V_DEADLINE 0x1u /* V1: no valid reply within D_ai */
#define CANARY_V_RANGE    0x2u /* V2: NaN/inf or |u| > u_max */
#define CANARY_V_RATE     0x4u /* V3: |u - u_prev_applied| > du_max */
#define CANARY_V_ENVELOPE 0x8u /* V4: one-step prediction leaves the envelope */

typedef struct {
    uint32_t magic;
    _Atomic uint32_t seq;
    union {
        canary_plant_state_t plant;
        canary_sup_metrics_t sup;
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
