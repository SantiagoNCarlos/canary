/*
 * rt.c - small QNX real-time helpers shared by all Canary target processes.
 *
 * QNX APIs used here (verified against the QNX SDP 8.0 docs):
 *  - ChannelCreate / ConnectAttach(_NTO_SIDE_CHANNEL):
 *    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/connectattach.html
 *  - SIGEV_PULSE_INIT + timer_create(CLOCK_MONOTONIC) + timer_settime, following the
 *    pulse-timer example in:
 *    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/timer_create.html
 *  - pthread_setschedparam(SCHED_FIFO):
 *    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/p/pthread_setschedparam.html
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include "rt.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>

uint64_t rt_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

int rt_set_fifo(int prio)
{
    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = prio;
    return pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
}

int rt_periodic_pulse_timer(int chid, int pulse_code, int pulse_prio,
                            uint64_t period_ns, timer_t *out_timer, int *out_coid)
{
    struct sigevent ev;
    struct itimerspec it;
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        return -1;
    }
    SIGEV_PULSE_INIT(&ev, coid, (short)pulse_prio, (short)pulse_code, 0); /* sigev_priority, sigev_code are short */
    if (timer_create(CLOCK_MONOTONIC, &ev, out_timer) == -1) {
        int e = errno;
        ConnectDetach(coid);
        errno = e;
        return -1;
    }
    it.it_value.tv_sec = (time_t)(period_ns / 1000000000ULL);
    it.it_value.tv_nsec = (long)(period_ns % 1000000000ULL);
    it.it_interval = it.it_value;
    if (timer_settime(*out_timer, 0, &it, NULL) == -1) {
        int e = errno;
        timer_delete(*out_timer);
        ConnectDetach(coid);
        errno = e;
        return -1;
    }
    *out_coid = coid;
    return 0;
}

/*
 * TIMER_ABSTIME: it_value is an absolute expiration time on the timer's clock;
 * TIMER_PRECISE: no default tolerance is applied to this timer.
 *   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/timer_settime.html
 */
int rt_periodic_pulse_timer_abs(int chid, int pulse_code, int pulse_prio, uint64_t period_ns,
                                timer_t *out_timer, int *out_coid, uint64_t *start_ns)
{
    struct sigevent ev;
    struct itimerspec it;
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        return -1;
    }
    SIGEV_PULSE_INIT(&ev, coid, (short)pulse_prio, (short)pulse_code, 0); /* sigev_priority, sigev_code are short */
    if (timer_create(CLOCK_MONOTONIC, &ev, out_timer) == -1) {
        int e = errno;
        ConnectDetach(coid);
        errno = e;
        return -1;
    }
    uint64_t t0 = rt_now_ns() + period_ns;
    t0 = (t0 + 999999ULL) / 1000000ULL * 1000000ULL;
    it.it_value.tv_sec = (time_t)(t0 / 1000000000ULL);
    it.it_value.tv_nsec = (long)(t0 % 1000000000ULL);
    it.it_interval.tv_sec = (time_t)(period_ns / 1000000000ULL);
    it.it_interval.tv_nsec = (long)(period_ns % 1000000000ULL);
    if (timer_settime(*out_timer, (int)(TIMER_ABSTIME | TIMER_PRECISE), &it, NULL) == -1) {
        int e = errno;
        timer_delete(*out_timer);
        ConnectDetach(coid);
        errno = e;
        return -1;
    }
    *out_coid = coid;
    *start_ns = t0;
    return 0;
}

void rt_late_init(rt_late_t *l, uint64_t t0, uint64_t period)
{
    l->t0 = t0;
    l->period = period;
    l->base = 0;
    l->blk_min = UINT64_MAX;
    l->n = 0;
}

uint64_t rt_late_update(rt_late_t *l, uint64_t now)
{
    const uint64_t P = l->period;
    if (now < l->t0) return 0;
    uint64_t phase = (now - l->t0) % P;
    uint64_t d = (phase + P - l->base) % P;
    if (d > P - P / 20) { /* earlier than the reference: the phase moved earlier */
        l->base = phase;
        d = 0;
    }
    if (d < l->blk_min) l->blk_min = d;
    if (++l->n >= 100) { /* move the reference to the best wake-up of this block */
        l->base = (l->base + l->blk_min) % P;
        l->blk_min = UINT64_MAX;
        l->n = 0;
    }
    return d;
}

/*
 * ThreadCtl(_NTO_TCTL_RUNMASK, (void *)mask): affinity of the calling thread
 *   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/threadctl.html
 */
int rt_set_runmask(uint64_t mask)
{
    if (mask == 0) return 0;
    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)mask) == -1) return errno;
    return 0;
}

static volatile int g_stop;

static void on_stop(int sig)
{
    (void)sig;
    g_stop = 1;
}

volatile int *rt_install_stop_handler(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_stop;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    return &g_stop;
}
