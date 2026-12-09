/*
 * ctrl_safe - the verified safety controller (CTL-2).
 *
 * Serves canary/ctrl_safe: for every CANARY_MSG_CTRL_REQ it replies with the
 * saturated LQR command u = -K x (K designed by host/train/lqr.py and stored
 * in common/params.json). Runs at SCHED_FIFO 50. It keeps QNX's default
 * priority inheritance on purpose: while serving the supervisor (55) it runs
 * at 55, so the safety path can never be starved by mid-priority work.
 *
 * Its channel is created WITHOUT _NTO_CHF_UNBLOCK so the supervisor's
 * TimerTimeout always unblocks it (see target/lib/ipc.c).
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/neutrino.h>

#include "canary_msg.h"
#include "ipc.h"
#include "log.h"
#include "params.h"
#include "rt.h"

static const double K[4] = CANARY_LQR_K;

static double lqr_u(const double x[4])
{
    double u = 0.0;
    for (int i = 0; i < 4; i++) {
        if (!isfinite(x[i])) return 0.0;
        u -= K[i] * x[i];
    }
    if (u > CANARY_PLANT_U_MAX) u = CANARY_PLANT_U_MAX;
    if (u < -CANARY_PLANT_U_MAX) u = -CANARY_PLANT_U_MAX;
    return u;
}

int main(void)
{
    log_init("ctrl_safe");
    volatile int *stop = rt_install_stop_handler();

    name_attach_t *att = NULL;
    int chid = ipc_server_attach(CANARY_NAME_CTRL_SAFE, _NTO_CHF_DISCONNECT | _NTO_CHF_COID_DISCONNECT, &att);
    if (chid == -1) {
        fprintf(stderr, "ctrl_safe: name_attach(%s): %s\n", CANARY_NAME_CTRL_SAFE, strerror(errno));
        return 1;
    }
    int r = rt_set_fifo(CANARY_PRIO_CTRL_SAFE);
    if (r != 0) {
        fprintf(stderr, "ctrl_safe: SCHED_FIFO %d: %s\n", CANARY_PRIO_CTRL_SAFE, strerror(r));
    }
    LOGI("ctrl_safe: serving %s, K=[%.3f %.3f %.3f %.3f]", CANARY_NAME_CTRL_SAFE, K[0], K[1], K[2], K[3]);
    fprintf(stderr, "ctrl_safe: running (prio %d)\n", CANARY_PRIO_CTRL_SAFE);

    ipc_rxbuf_t msg;
    uint64_t served = 0;
    while (!*stop) {
        struct _msg_info info;
        rcvid_t rcvid = MsgReceive(chid, &msg, sizeof msg, &info);
        if (rcvid == -1) {
            continue;
        }
        if (rcvid > 0 && !ipc_client_ok(&info, "ctrl_safe")) {
            MsgError(rcvid, EPERM); /* ISO-2: not a legitimate client */
            continue;
        }
        if (ipc_handle_system(rcvid, &msg) || rcvid == 0) {
            continue;
        }
        if (msg.type == CANARY_MSG_CTRL_REQ) {
            if (ipc_refuse_short(rcvid, &info, sizeof(canary_ctrl_req_t))) continue;
            const canary_ctrl_req_t *req = (const canary_ctrl_req_t *)&msg;
            canary_ctrl_rep_t rep = {0, req->seq, lqr_u(req->x), 0, 0, 0, 0};
            MsgReply(rcvid, EOK, &rep, sizeof rep);
            served++;
        } else {
            MsgError(rcvid, ENOSYS);
        }
    }
    name_detach(att, 0);
    LOGI("ctrl_safe: stopped after %llu requests", (unsigned long long)served);
    return 0;
}
