/*
 * sup.h - state shared by the supervisor's threads.
 *
 *   main thread (prio 55, 10 ms): authority, rules (a)/(b), active/standby,
 *       promotion, probation, rollback. Single writer of the active pointer.
 *   AI caller threads (prio 54, one per slot, ai_call.c): the only threads
 *       that send to the active AI for the loop, so a starved or hung AI never
 *       blocks the loop past its own deadline.
 *   eval thread (prio 25): shadow live checks, twin rollouts, rule (c)
 *       verdicts, promotion/rejection of the shadow, and every name_open /
 *       name_close of AI connections (so the 10 ms loop never blocks on the
 *       name server: SUP-8).
 *
 * The threads share no lock (a mutex would let the eval thread delay the
 * 10 ms loop). Data goes through:
 *   - small seqlocks (bounded retries) for the per-tick snapshot and the
 *     rule (c) job, main -> eval
 *   - C11 atomics for single-word mailboxes, both ways
 *   - a pulse to the eval thread's private channel, sent only when the eval
 *     thread is idle (so pulses never pile up in the kernel)
 *
 * AI connections live in slots. A slot is allocated (in_use 0 -> 1) by the
 * eval thread for a new shadow, or by main() for the start-up model; its ver
 * and name are then immutable until it is freed. The main thread never
 * closes a connection: it marks the slot `dead` (role dropped) or moves a
 * broken coid to `stale_coid`, and the eval thread closes it.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef CANARY_SUP_H
#define CANARY_SUP_H

#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include <sys/neutrino.h>

#include "canary_msg.h"
#include "canary_shm.h"

#define SUP_SLOTS 4
#define EVAL_PULSE_TICK (_PULSE_CODE_MINAVAIL + 3)
#define EVAL_PULSE_STOP (_PULSE_CODE_MINAVAIL + 4)
#define EVAL_PULSE_HAM  (_PULSE_CODE_MINAVAIL + 5) /* HAM-2: value = slot */

typedef struct {
    char ver[CANARY_VER_LEN];
    char name[48];          /* canary/ai/<ver> */
    _Atomic int coid;       /* -1: not connected */
    _Atomic int stale_coid; /* broken connection handed to the eval thread to close */
    _Atomic int in_use;
    _Atomic int dead;       /* role dropped by the main thread: eval closes and frees */
    _Atomic int ham_armed;  /* HAM-2 notification attached */
    _Atomic int pid;        /* pid serving the connection (kill on hang), -1 unknown */
} slot_t;

/* Per-tick snapshot, main -> eval. */
typedef struct {
    uint64_t tick;
    double x[4];
    double u_safe;
    int32_t in_env;
    int32_t active;         /* slot of the active model, -1 none */
    int32_t platform_fault; /* the supervisor was late in this tick */
    int32_t life;           /* enum canary_life of the active model (no promotion during probation, R2) */
} tickdata_t;

/* Rule (c) job: x_k just left E. */
typedef struct {
    uint64_t tick;
    double x[4];
    int32_t active; /* slot to judge, -1 none (the shadow is judged too) */
    int32_t reserved;
} job_t;

typedef struct {
    slot_t slots[SUP_SLOTS];

    _Atomic uint32_t tick_seq;
    tickdata_t tick;
    _Atomic uint32_t job_seq;
    job_t job;

    _Atomic int eval_waiting; /* eval thread is (about to be) blocked in MsgReceivePulse */
    int eval_coid;            /* side-channel connection to the eval thread's channel */

    /* main -> eval: new shadow request */
    _Atomic int req_shadow;
    char req_ver[CANARY_VER_LEN];

    /* eval -> main */
    _Atomic int promote_slot; /* -1 none */
    _Atomic int guilty_c_slot; /* rule (c) found this slot guilty, -1 none */
    _Atomic uint64_t guilty_c_tick; /* tick of that excursion (written before guilty_c_slot, R5) */

    /* eval -> main: the eval thread is waiting on an AI instance (a message to
     * slot eval_ai_slot since eval_ai_since_ns), -1 none. An instance can hold
     * a REPLY-blocked client for ever (its own channel with _NTO_CHF_UNBLOCK
     * defeats TimerTimeout), so the main thread asks model_mgr to kill one
     * that holds the eval thread longer than EVAL_AI_WDOG_NS (review R1). */
    _Atomic int eval_ai_slot;
    _Atomic uint64_t eval_ai_since_ns;

    char stress_ver[CANARY_VER_LEN]; /* supervisor -X <ver>: twin rollouts in a loop (experiment), "" = off */
    uint64_t runmask;                /* CPU affinity of both threads (0 = any) */
    /* eval -> main: events for the black box (single producer, single consumer) */
#define EVQ_N 64
    canary_event_t evq[EVQ_N];
    _Atomic uint32_t evq_w, evq_r;
    _Atomic uint32_t evq_dropped;
    _Atomic uint64_t u_shadow_bits; /* last live u_shadow (double bits), for the black box */
    _Atomic int shadow_pub;         /* slot of the shadow, -1 none */
    _Atomic int twin_busy; /* eval thread is running twin work in this wake-up (diagnostics) */
    _Atomic int stop;
} sup_shared_t;

#define EVAL_AI_WDOG_NS 1000000000ULL    /* 1 s: a twin or live request takes at most D_ai */
#define EVAL_AI_WDOG_REPEAT_NS 1000000000ULL

/* Seqlock helpers for in-process snapshots (single writer). */
static inline void sl_write(_Atomic uint32_t *seq, void *dst, const void *src, size_t n)
{
    atomic_fetch_add_explicit(seq, 1u, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    memcpy(dst, src, n);
    atomic_thread_fence(memory_order_release);
    atomic_fetch_add_explicit(seq, 1u, memory_order_relaxed);
}

/* Returns the (even) sequence number of a consistent copy, or 0 on failure
 * after max_tries (sequence numbers start at 0 and only a written box is >0). */
static inline uint32_t sl_read(_Atomic uint32_t *seq, const void *src, void *dst, size_t n, int max_tries)
{
    for (int i = 0; i < max_tries; i++) {
        uint32_t a = atomic_load_explicit(seq, memory_order_acquire);
        if (a & 1u) continue;
        memcpy(dst, src, n);
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(seq, memory_order_relaxed) == a) return a;
    }
    return 0;
}

/* Bounded copy of a version string into a CANARY_VER_LEN buffer (always NUL-terminated). */
static inline void ver_copy(char dst[CANARY_VER_LEN], const char *src)
{
    size_t n = 0;
    while (n < CANARY_VER_LEN - 1 && src && src[n]) n++;
    memset(dst, 0, CANARY_VER_LEN);
    if (src) memcpy(dst, src, n); /* memcpy from NULL is undefined even for n = 0 (gcc -fanalyzer) */
}

/* eval.c */
int eval_start(sup_shared_t *sh);
void eval_stop(sup_shared_t *sh);

/* ai_call.c: the loop's AI requests go through one caller thread per slot */
int ai_call_start(sup_shared_t *sh);
void ai_call_stop(void);
/* One request to the AI in `slot` with the loop's own deadline. Returns 0 and
 * *u, or an errno (ETIMEDOUT also when *busy: the slot's previous request has
 * not returned, nothing was sent; *rtt is then the time since that request).
 * *own_fault: the error came from the supervisor's own channels, not from the
 * model (the loop treats the tick as a platform fault: nothing blamed). */
int ai_call(int slot, int coid, const canary_ctrl_req_t *req, uint64_t deadline_ns, double *u, uint64_t *rtt,
            canary_ctrl_rep_t *rep, int *busy, int *own_fault);

#endif /* CANARY_SUP_H */
