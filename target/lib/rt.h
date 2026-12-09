/*
 * rt.h - small QNX real-time helpers shared by all Canary target processes.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef CANARY_RT_H
#define CANARY_RT_H

#include <stdint.h>
#include <time.h>

/* Monotonic time in nanoseconds. */
uint64_t rt_now_ns(void);

/* Switch the calling thread to SCHED_FIFO at the given priority. 0 on success. */
int rt_set_fifo(int prio);

/*
 * Create a periodic CLOCK_MONOTONIC timer that delivers a pulse with the given
 * code to channel `chid`. The pulse is delivered at priority `pulse_prio`.
 * Returns 0 on success and fills *out_timer / *out_coid.
 */
int rt_periodic_pulse_timer(int chid, int pulse_code, int pulse_prio,
                            uint64_t period_ns, timer_t *out_timer, int *out_coid);

/*
 * Same, but the first expiration is at the absolute CLOCK_MONOTONIC time
 * *start_ns (rounded up to a whole ms and at least one period from now) and
 * the timer is TIMER_PRECISE, so expiration n is due at exactly
 * *start_ns + n * period_ns: the caller can measure its own wake-up lateness.
 */
int rt_periodic_pulse_timer_abs(int chid, int pulse_code, int pulse_prio, uint64_t period_ns,
                                timer_t *out_timer, int *out_coid, uint64_t *start_ns);

/*
 * Wake-up lateness of a periodic timer, in O(1) per tick. Measured against the
 * timer's own phase, not against t0 + n * period: after a long stall the QNX
 * periodic timer may keep a later phase (seen on QEMU), and the first
 * expiration lands on a 1 ms clock tick anyway. The reference phase is the
 * best (earliest) wake-up of the previous block of 100 ticks; an earlier
 * wake-up moves it at once. Lateness = how much later than that this tick
 * woke up, so a constant offset is not counted, only jitter and stalls.
 */
typedef struct {
    uint64_t t0, period, base, blk_min;
    uint32_t n;
} rt_late_t;
void rt_late_init(rt_late_t *l, uint64_t t0, uint64_t period);
uint64_t rt_late_update(rt_late_t *l, uint64_t now);

/* Restrict the calling thread to the CPUs in mask (0: leave it alone).
 * ThreadCtl(_NTO_TCTL_RUNMASK) acts on the calling thread only, and threads it
 * creates do not inherit it, so every thread calls this itself. 0 or errno. */
int rt_set_runmask(uint64_t mask);

/* Install SIGTERM/SIGINT handlers that set the returned flag to 1. */
volatile int *rt_install_stop_handler(void);

#endif /* CANARY_RT_H */
