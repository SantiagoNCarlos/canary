/*
 * canary_tmoprobe - QNX-3 side experiment: how long does a MsgSend() with a
 * TimerTimeout() deadline really block when the server cannot get the CPU?
 *
 * Sends <count> CTRL_REQ messages to canary/ai/<ver> (a ctrl_ai or fake_ai
 * instance), one every <gap> ms, each with a <deadline> us TimerTimeout, from
 * a SCHED_FIFO <prio> thread, and prints for each one the wall time spent in
 * MsgSend() and its result (ok / errno). Used by test_qnx3_inherit.sh to show
 * whether the kernel deadline still holds when the server thread is READY but
 * starved by a higher-priority load on its CPU.
 *
 * Usage: canary_tmoprobe -n ver [-c count] [-g gap_ms] [-d deadline_us] [-p prio]
 *
 * TimerTimeout(): https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/timertimeout.html
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <unistd.h>

#include "canary_msg.h"
#include "ipc.h"
#include "rt.h"

int main(int argc, char **argv)
{
    const char *ver = "test";
    int count = 10, gap_ms = 100, prio = 55, opt;
    unsigned long deadline_us = 3000;
    while ((opt = getopt(argc, argv, "n:c:g:d:p:")) != -1) {
        switch (opt) {
        case 'n': ver = optarg; break;
        case 'c': count = atoi(optarg); break;
        case 'g': gap_ms = atoi(optarg); break;
        case 'd': deadline_us = strtoul(optarg, NULL, 10); break;
        case 'p': prio = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: canary_tmoprobe -n ver [-c count] [-g gap_ms] [-d deadline_us] [-p prio]\n");
            return 2;
        }
    }
    char name[64];
    snprintf(name, sizeof name, "%s%s", CANARY_NAME_AI_PREFIX, ver);
    int coid = name_open(name, 0);
    if (coid == -1) {
        fprintf(stderr, "canary_tmoprobe: name_open(%s): %s\n", name, strerror(errno));
        return 1;
    }
    int r = rt_set_fifo(prio);
    if (r != 0) fprintf(stderr, "canary_tmoprobe: SCHED_FIFO %d: %s\n", prio, strerror(r));
    canary_ctrl_req_t req = {.type = CANARY_MSG_CTRL_REQ};
    canary_ctrl_rep_t rep;
    for (int i = 0; i < count; i++) {
        req.seq = (uint32_t)(i + 1);
        uint64_t t0 = rt_now_ns();
        long ret = ipc_send_deadline(coid, &req, sizeof req, &rep, sizeof rep, (uint64_t)deadline_us * 1000u);
        int err = errno;
        uint64_t dt = rt_now_ns() - t0;
        printf("send %d: %s after %.1f us (deadline %lu us)\n", i + 1, ret == -1 ? strerror(err) : "ok",
               (double)dt / 1000.0, deadline_us);
        fflush(stdout);
        if (gap_ms > 0) usleep((useconds_t)gap_ms * 1000u);
    }
    return 0;
}
