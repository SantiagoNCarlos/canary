/*
 * timerlat - wake-up lateness of a 10 ms periodic pulse timer at SCHED_FIFO 55
 * (the supervisor's setup: absolute, ms-aligned start, TIMER_PRECISE), to tell
 * platform jitter (QEMU) from drift between the timer and CLOCK_MONOTONIC.
 *
 * Lateness is measured like the supervisor does (rt_late_update: against
 * the timer's own phase). Prints, per block of 100 ticks: min / mean / max lateness and the count of
 * ticks later than the threshold; at the end, a histogram.
 *
 * Usage: timerlat [-n blocks] [-t threshold_us]
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/neutrino.h>

#include "ipc.h"
#include "params.h"
#include "rt.h"

#define CODE (_PULSE_CODE_MINAVAIL + 1)

int main(int argc, char **argv)
{
    int blocks = 30, thr_us = CANARY_PLATFORM_LATE_US, opt;
    while ((opt = getopt(argc, argv, "n:t:")) != -1) {
        if (opt == 'n') blocks = atoi(optarg);
        if (opt == 't') thr_us = atoi(optarg);
    }
    int chid = ChannelCreate(_NTO_CHF_PRIVATE);
    if (chid == -1 || rt_set_fifo(CANARY_PRIO_SUPERVISOR) != 0) {
        perror("timerlat");
        return 1;
    }
    timer_t tid;
    int coid;
    uint64_t t0;
    const uint64_t P = CANARY_TIMING_PERIOD_NS;
    if (rt_periodic_pulse_timer_abs(chid, CODE, CANARY_PRIO_SUPERVISOR, P, &tid, &coid, &t0) != 0) {
        perror("timer");
        return 1;
    }
    rt_late_t lat;
    rt_late_init(&lat, t0, P);
    static const uint64_t edges[6] = {250000, 500000, 1000000, 2000000, 5000000, 10000000};
    uint64_t hist[7] = {0}, total = 0, over_all = 0;
    printf("block  min_us  mean_us  max_us  >%dus\n", thr_us);
    for (int b = 0; b < blocks; b++) {
        uint64_t mn = UINT64_MAX, mx = 0, sum = 0, over = 0;
        for (int k = 0; k < 100; k++) {
            struct _pulse p;
            if (MsgReceivePulse(chid, &p, sizeof p, NULL) == -1) continue;
            uint64_t now = rt_now_ns();
            uint64_t late = rt_late_update(&lat, now);
            if (late < mn) mn = late;
            if (late > mx) mx = late;
            sum += late;
            if (late > (uint64_t)thr_us * 1000u) over++;
            int h = 0;
            while (h < 6 && late >= edges[h]) h++;
            hist[h]++;
            total++;
        }
        over_all += over;
        printf("%5d %7.1f %8.1f %7.1f %5llu\n", b, mn / 1e3, sum / 100 / 1e3, mx / 1e3, (unsigned long long)over);
    }
    printf("total %llu ticks, %llu over %d us (%.1f%%)\n", (unsigned long long)total, (unsigned long long)over_all,
           thr_us, 100.0 * (double)over_all / (double)total);
    printf("hist: <0.25ms %llu, <0.5 %llu, <1 %llu, <2 %llu, <5 %llu, <10 %llu, >=10 %llu\n",
           (unsigned long long)hist[0], (unsigned long long)hist[1], (unsigned long long)hist[2],
           (unsigned long long)hist[3], (unsigned long long)hist[4], (unsigned long long)hist[5],
           (unsigned long long)hist[6]);
    return 0;
}
