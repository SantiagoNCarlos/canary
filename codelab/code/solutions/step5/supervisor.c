/*
 * supervisor.c, step 5 - asks the worker for a command every 100 ms. When the
 * answer does not arrive within the deadline, it applies a safe command
 * instead, in the same period.
 *
 * Usage: supervisor
 *
 * QNX SDP 8.0 references:
 *   name_open():    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/n/name_open.html
 *   MsgSend():      https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/m/msgsend.html
 *   TimerTimeout(): https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/timertimeout.html
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <string.h>
#include <sys/dispatch.h>
#include <unistd.h>

#include "common.h"

#define PERIOD_NS 100000000u /* 100 ms */
#define DEADLINE_NS 20000000u /* 20 ms */
#define SAFE_COMMAND 0.0

static int g_worker = -1; /* our connection to the worker */

/* Ask the worker for a command. Returns 0, or why there is no answer. */
static int ask_worker(const request_t *req, reply_t *rep)
{
    uint64_t timeout = DEADLINE_NS;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &timeout, NULL);
    if (MsgSend(g_worker, req, sizeof *req, rep, sizeof *rep) == -1) return errno;
    return 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    pin_to_cpu(0);
    set_priority(18);
    for (int i = 0; i < 50 && g_worker == -1; i++) { /* give the worker up to 5 s to start */
        g_worker = name_open(WORKER_NAME, 0);
        if (g_worker == -1) usleep(100000);
    }
    if (g_worker == -1) {
        perror("name_open (is the worker running?)");
        return 1;
    }
    printf("supervisor: priority 18, CPU 0, period 100 ms\n");

    uint64_t next = now_ns() + PERIOD_NS;
    unsigned missed = 0;
    for (uint32_t seq = 1;; seq++) {
        struct timespec ts = {(time_t)(next / 1000000000u), (long)(next % 1000000000u)};
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
        const uint64_t woke = now_ns();

        request_t req = {.type = MSG_REQUEST, .seq = seq, .sensor = (double)((int)(seq % 20) - 10) / 10.0};
        reply_t rep = {0};
        const int err = ask_worker(&req, &rep);
        const uint64_t took = now_ns() - woke;

        if (err == 0) {
            if (missed > 0) printf("       worker is back after %u missed periods\n", missed);
            missed = 0;
            printf("%5u  late %6.1f ms  call %7.1f ms  worker %+.2f\n", seq, (double)(woke - next) / 1e6,
                   (double)took / 1e6, rep.command);
        } else {
            missed++;
            printf("%5u  late %6.1f ms  call %7.1f ms  SAFE   %+.2f  (%s)\n", seq, (double)(woke - next) / 1e6,
                   (double)took / 1e6, SAFE_COMMAND, strerror(err));
        }

        next += PERIOD_NS;
        while (next <= now_ns()) next += PERIOD_NS; /* after a stall, skip the periods we lost */
    }
}
