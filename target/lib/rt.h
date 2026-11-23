/*
 * rt.h - small QNX real-time helpers shared by all Canary target processes.
 *
 * Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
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

/* Install SIGTERM/SIGINT handlers that set the returned flag to 1. */
volatile int *rt_install_stop_handler(void);

#endif /* CANARY_RT_H */
