/*
 * supervisor.c - asks the worker for a command every 100 ms. When the answer
 * does not arrive within the deadline, it applies a safe command instead, in
 * the same period. This is the final version (step 8): a helper thread makes
 * the call to the worker, and the loop waits on its own channel.
 *
 * Usage: supervisor
 *
 * QNX SDP 8.0 references:
 *   name_open():       https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/n/name_open.html
 *   MsgSend():         https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/m/msgsend.html
 *   TimerTimeout():    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/timertimeout.html
 *   ChannelCreate():   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/channelcreate.html
 *   ConnectAttach():   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/connectattach.html
 *   MsgSendPulse():    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/m/msgsendpulse.html
 *   MsgReceivePulse(): https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/m/msgreceivepulse.html
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/dispatch.h>
#include <unistd.h>

#include "common.h"

#define PERIOD_NS 100000000u /* 100 ms */
#define DEADLINE_NS 20000000u /* 20 ms */
#define SAFE_COMMAND 0.0

static int g_worker = -1; /* our connection to the worker */

/* The helper thread and the two private channels between it and the loop. */
static int g_call_chid, g_call_coid; /* loop -> helper: "make the call" */
static int g_done_chid, g_done_coid; /* helper -> loop: "the call returned" */
static request_t g_req;
static reply_t g_rep;
static int g_err;
static atomic_int g_busy;

static void *helper(void *arg)
{
    (void)arg;
    set_priority(17);
    for (;;) {
        struct _pulse p;
        if (MsgReceivePulse(g_call_chid, &p, sizeof p, NULL) == -1) continue;
        uint64_t timeout = DEADLINE_NS;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &timeout, NULL);
        g_err = MsgSend(g_worker, &g_req, sizeof g_req, &g_rep, sizeof g_rep) == -1 ? errno : 0;
        uint32_t seq = g_req.seq;
        atomic_store(&g_busy, 0);
        MsgSendPulse(g_done_coid, 18, 1, (int)seq);
    }
    return NULL;
}

static int start_helper(void)
{
    g_call_chid = ChannelCreate(_NTO_CHF_PRIVATE);
    g_done_chid = ChannelCreate(_NTO_CHF_PRIVATE);
    if (g_call_chid == -1 || g_done_chid == -1) return -1;
    g_call_coid = ConnectAttach(0, 0, g_call_chid, _NTO_SIDE_CHANNEL, 0);
    g_done_coid = ConnectAttach(0, 0, g_done_chid, _NTO_SIDE_CHANNEL, 0);
    if (g_call_coid == -1 || g_done_coid == -1) return -1;
    pthread_t tid;
    return pthread_create(&tid, NULL, helper, NULL) == 0 ? 0 : -1;
}

/* Ask the worker for a command. Returns 0, or why there is no answer. */
static int ask_worker(const request_t *req, reply_t *rep)
{
    if (atomic_load(&g_busy)) return EBUSY; /* still stuck on an earlier request */
    g_req = *req;
    atomic_store(&g_busy, 1);
    MsgSendPulse(g_call_coid, 17, 1, 0);

    const uint64_t until = now_ns() + DEADLINE_NS;
    for (;;) {
        uint64_t t = until;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE | TIMER_ABSTIME, NULL, &t, NULL);
        struct _pulse p;
        if (MsgReceivePulse(g_done_chid, &p, sizeof p, NULL) == -1) return errno;
        if ((uint32_t)p.value.sival_int != req->seq) continue; /* a late answer to an older request */
        if (g_err != 0) return g_err;
        *rep = g_rep;
        return 0;
    }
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
    if (start_helper() == -1) {
        perror("start_helper");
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
