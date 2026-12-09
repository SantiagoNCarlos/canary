/*
 * envprobe - ENV-3 helper. Reports the facts about the target that Canary
 * depends on: identity, clock period, whether SCHED_FIFO priorities can be
 * set, and how well a 10 ms pulse timer keeps time under QEMU.
 *
 * Usage: envprobe [-n ticks] [-p prio]
 *
 * QNX APIs:
 *  - ClockPeriod():
 *    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/clockperiod.html
 *  - MsgReceivePulse():
 *    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/m/msgreceivepulse.html
 *  - see target/lib/rt.c for the timer / channel calls.
 *
 * This is a diagnostic tool, not part of the control loop: printf is fine here.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/neutrino.h>

#include "rt.h"

#define PROBE_PULSE_CODE (_PULSE_CODE_MINAVAIL + 1)
#define PERIOD_NS 10000000ull

int main(int argc, char **argv)
{
    int ticks = 300;
    int prio = 55;
    int opt;
    while ((opt = getopt(argc, argv, "n:p:")) != -1) {
        if (opt == 'n') ticks = atoi(optarg);
        else if (opt == 'p') prio = atoi(optarg);
    }
    if (ticks < 2) ticks = 2;

    printf("uid=%d euid=%d gid=%d\n", (int)getuid(), (int)geteuid(), (int)getgid());

    struct _clockperiod cp;
    if (ClockPeriod(CLOCK_MONOTONIC, NULL, &cp, 0) == 0) {
        printf("clock_period_ns=%u\n", (unsigned)cp.nsec);
    } else {
        printf("clock_period_ns=ERR(%s)\n", strerror(errno));
    }

    int r = rt_set_fifo(prio);
    printf("sched_fifo_prio_%d=%s\n", prio, r == 0 ? "ok" : strerror(r));

    int chid = ChannelCreate(0);
    if (chid == -1) {
        printf("ChannelCreate failed: %s\n", strerror(errno));
        return 1;
    }
    timer_t tid;
    int coid;
    if (rt_periodic_pulse_timer(chid, PROBE_PULSE_CODE, prio, PERIOD_NS, &tid, &coid) != 0) {
        printf("timer setup failed: %s\n", strerror(errno));
        return 1;
    }

    struct _pulse p;
    uint64_t prev = 0, sum = 0, minp = UINT64_MAX, maxp = 0;
    int late = 0, n = 0;
    for (int i = 0; i < ticks; i++) {
        if (MsgReceivePulse(chid, &p, sizeof p, NULL) == -1) {
            printf("MsgReceivePulse failed: %s\n", strerror(errno));
            return 1;
        }
        uint64_t now = rt_now_ns();
        if (prev != 0) {
            uint64_t d = now - prev;
            sum += d;
            if (d < minp) minp = d;
            if (d > maxp) maxp = d;
            if (d > PERIOD_NS + PERIOD_NS / 2) late++;
            n++;
        }
        prev = now;
    }
    printf("timer_period_target_us=%llu ticks=%d mean_us=%.1f min_us=%.1f max_us=%.1f late_gt_15ms=%d\n",
           (unsigned long long)(PERIOD_NS / 1000), n, (double)sum / n / 1000.0,
           (double)minp / 1000.0, (double)maxp / 1000.0, late);
    timer_delete(tid);
    return 0;
}
