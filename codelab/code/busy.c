/*
 * busy.c - a CPU-bound process at a priority of your choice, pinned to
 * CPU 1. Once a second it reports how much CPU it got, and it exits by itself.
 * Time it spends waiting for the CPU counts as CPU it did not get.
 *
 * Usage: busy [-p prio] [-t seconds]      (defaults 15, 10)
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdlib.h>
#include <unistd.h>

#include "common.h"

int main(int argc, char **argv)
{
    int prio = 15, secs = 10, opt;
    while ((opt = getopt(argc, argv, "p:t:")) != -1) {
        if (opt == 'p') prio = atoi(optarg);
        else if (opt == 't') secs = atoi(optarg);
        else return 2;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    const uint64_t start = now_ns(), end = start + (uint64_t)secs * 1000000000u;
    set_priority(prio);
    printf("busy: priority %d on CPU 1 for %d s\n", prio, secs);
    pin_to_cpu(1); /* from here on we only run when CPU 1 is free for us */

    uint64_t last = start, report = start, got = 0;
    for (;;) {
        const uint64_t t = now_ns();
        if (t - last < 1000000u) got += t - last; /* we ran without a gap */
        last = t;
        if (t - report >= 1000000000u || t >= end) {
            printf("busy: got %3u %% of CPU 1 over the last %.1f s\n", (unsigned)(got * 100u / (t - report)),
                   (double)(t - report) / 1e9);
            report = t;
            got = 0;
        }
        if (t >= end) break;
    }
    printf("busy: done\n");
    return 0;
}
