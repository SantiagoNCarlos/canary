/*
 * common.h - shared by the codelab's worker, supervisor and busy programs.
 *
 * QNX SDP 8.0 references:
 *   pthread_setschedparam(): https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/p/pthread_setschedparam.html
 *   ThreadCtl(_NTO_TCTL_RUNMASK): https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/threadctl.html
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef CODELAB_COMMON_H
#define CODELAB_COMMON_H

#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include <time.h>

#define WORKER_NAME "codelab_worker" /* the name the worker registers */
#define MSG_REQUEST (_IO_MAX + 1)    /* our message type, above the system range */

/* What the supervisor sends every period, and what the worker answers. */
typedef struct {
    uint16_t type; /* MSG_REQUEST */
    uint32_t seq;
    double sensor;
} request_t;

typedef struct {
    uint32_t seq;
    double command;
} reply_t;

static inline uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

/* Run the calling thread at a fixed priority with FIFO scheduling. */
static inline void set_priority(int prio)
{
    struct sched_param sp = {.sched_priority = prio};
    int e = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (e != 0) fprintf(stderr, "pthread_setschedparam(%d) failed: error %d\n", prio, e);
}

/* Keep the calling thread on one CPU, so the experiments are repeatable. */
static inline void pin_to_cpu(int cpu)
{
    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)(1u << cpu)) == -1) perror("ThreadCtl(RUNMASK)");
}

#endif
