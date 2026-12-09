/*
 * fake_ai - test double for ctrl_ai used to verify the supervisor's deadline
 * handling (SUP-2) before the real MLP inference exists (AI-3).
 *
 * Serves canary/ai/<ver> at SCHED_FIFO 20 and answers u = -gain * K x.
 * Faults, triggered by signals so they can be injected from the shell:
 *   SIGUSR1  hang: the next request is received and then never answered
 *            (busy loop) - the worst case, the supervisor is REPLY-blocked
 *   SIGHUP   nan: answer NaN
 *   SIGALRM  spike: add +8 N to every answer (breaks the rate limit V3)
 *   SIGUSR2  clear every fault (a pending hung request is answered late)
 *
 * Channel flags (to demonstrate QNX-3 and the TimerTimeout/UNBLOCK pitfall):
 *   default  _NTO_CHF_FIXED_PRIORITY: no priority inheritance, a hang spins at 20
 *   -I       inherit the client's priority (QNX default): a hang spins at 55
 *   -U       add _NTO_CHF_UNBLOCK: a REPLY-blocked client can no longer be
 *            unblocked by its TimerTimeout (the kernel asks this server instead)
 *
 * Usage: fake_ai [-n ver] [-g gain] [-I] [-U]
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/neutrino.h>

#include "canary_msg.h"
#include "ipc.h"
#include "log.h"
#include "params.h"
#include "rt.h"

static const double K[4] = CANARY_LQR_K;
static volatile sig_atomic_t g_hang, g_nan, g_spike;

static void on_usr(int sig)
{
    if (sig == SIGUSR1) g_hang = 1;
    else if (sig == SIGHUP) g_nan = 1;
    else if (sig == SIGALRM) g_spike = 1;
    else g_hang = g_nan = g_spike = 0;
}

int main(int argc, char **argv)
{
    const char *ver = "test";
    double gain = 1.0;
    unsigned flags = _NTO_CHF_DISCONNECT | _NTO_CHF_COID_DISCONNECT | _NTO_CHF_FIXED_PRIORITY;
    int opt;
    while ((opt = getopt(argc, argv, "n:g:IU")) != -1) {
        switch (opt) {
        case 'n': ver = optarg; break;
        case 'g': gain = atof(optarg); break;
        case 'I': flags &= ~(unsigned)_NTO_CHF_FIXED_PRIORITY; break;
        case 'U': flags |= _NTO_CHF_UNBLOCK; break;
        default:
            fprintf(stderr, "usage: fake_ai [-n ver] [-g gain] [-I] [-U]\n");
            return 2;
        }
    }
    char name[64];
    snprintf(name, sizeof name, "%s%s", CANARY_NAME_AI_PREFIX, ver);

    log_init("fake_ai");
    volatile int *stop = rt_install_stop_handler();
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_usr;
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGALRM, &sa, NULL);

    name_attach_t *att = NULL;
    int chid = ipc_server_attach(name, flags, &att);
    if (chid == -1) {
        fprintf(stderr, "fake_ai: name_attach(%s): %s\n", name, strerror(errno));
        return 1;
    }
    rt_set_fifo(CANARY_PRIO_CTRL_AI);
    fprintf(stderr, "fake_ai: serving %s (prio %d, fixed_priority=%d, unblock=%d)\n", name, CANARY_PRIO_CTRL_AI,
            !!(flags & _NTO_CHF_FIXED_PRIORITY), !!(flags & _NTO_CHF_UNBLOCK));
    LOGI("fake_ai: serving %s fixed_priority=%d", name, !!(flags & _NTO_CHF_FIXED_PRIORITY));

    ipc_rxbuf_t msg;
    while (!*stop) {
        rcvid_t rcvid = MsgReceive(chid, &msg, sizeof msg, NULL);
        if (rcvid == -1) continue;
        if (ipc_handle_system(rcvid, &msg) || rcvid == 0) continue;
        if (msg.type != CANARY_MSG_CTRL_REQ) {
            MsgError(rcvid, ENOSYS);
            continue;
        }
        const canary_ctrl_req_t *req = (const canary_ctrl_req_t *)&msg;
        if (g_hang) {
            LOGW("fake_ai: hanging on request %u", (unsigned)req->seq);
            volatile uint64_t spin = 0;
            while (g_hang && !*stop) spin++; /* deliberate busy hang */
            LOGI("fake_ai: recovered after %llu spins", (unsigned long long)spin);
        }
        double u = 0.0;
        for (int i = 0; i < 4; i++) u -= gain * K[i] * req->x[i];
        if (u > CANARY_PLANT_U_MAX) u = CANARY_PLANT_U_MAX;
        if (u < -CANARY_PLANT_U_MAX) u = -CANARY_PLANT_U_MAX;
        if (g_spike) u += 8.0;
        if (g_nan) u = NAN;
        canary_ctrl_rep_t rep = {0, req->seq, u, 0, 0, 0, 0};
        MsgReply(rcvid, EOK, &rep, sizeof rep); /* fails harmlessly if the client timed out */
    }
    name_detach(att, 0);
    return 0;
}
