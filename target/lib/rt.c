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
 * Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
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
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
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
    SIGEV_PULSE_INIT(&ev, coid, pulse_prio, pulse_code, 0);
    if (timer_create(CLOCK_MONOTONIC, &ev, out_timer) == -1) {
        int e = errno;
        ConnectDetach(coid);
        errno = e;
        return -1;
    }
    it.it_value.tv_sec = (time_t)(period_ns / 1000000000ull);
    it.it_value.tv_nsec = (long)(period_ns % 1000000000ull);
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
