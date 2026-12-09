/*
 * actuator_drv - the "actuator ECU" and the only path to the actuator (ACT-1).
 *
 * Serves canary/actuator at SCHED_FIFO 58. Each CANARY_MSG_ACT_CMD from the
 * supervisor is forwarded to plant_sim (loopback mode, the default) with a
 * deadline, and the applied force is returned to the supervisor.
 *
 * The serial mode towards the STM32 Nucleo (ACT-2) is gated behind the
 * hardware gate of the project brief and intentionally not implemented here.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "canary_msg.h"
#include "ipc.h"
#include "log.h"
#include "params.h"
#include "rt.h"

#define PLANT_DEADLINE_NS (CANARY_TIMING_D_ACT_NS / 2)

static int g_plant = -1;
static uint64_t g_last_open_ns;

/* (Re)connect to plant_sim at most every 100 ms; only on the failure path. */
static void plant_connect(void)
{
    uint64_t now = rt_now_ns();
    if (g_plant != -1 || now - g_last_open_ns < 100000000ULL) return;
    g_last_open_ns = now;
    g_plant = name_open(CANARY_NAME_PLANT, 0);
    if (g_plant != -1) LOGI("actuator: connected to %s", CANARY_NAME_PLANT);
}

int main(void)
{
    log_init("actuator_drv");
    volatile int *stop = rt_install_stop_handler();

    name_attach_t *att = NULL;
    int chid = ipc_server_attach(CANARY_NAME_ACTUATOR, _NTO_CHF_DISCONNECT | _NTO_CHF_COID_DISCONNECT, &att);
    if (chid == -1) {
        fprintf(stderr, "actuator_drv: name_attach(%s): %s\n", CANARY_NAME_ACTUATOR, strerror(errno));
        return 1;
    }
    int r = rt_set_fifo(CANARY_PRIO_ACTUATOR_DRV);
    if (r != 0) {
        fprintf(stderr, "actuator_drv: SCHED_FIFO %d: %s\n", CANARY_PRIO_ACTUATOR_DRV, strerror(r));
    }
    plant_connect();
    fprintf(stderr, "actuator_drv: running in loopback mode (prio %d)\n", CANARY_PRIO_ACTUATOR_DRV);
    LOGI("actuator: loopback mode");

    ipc_rxbuf_t msg;
    uint64_t fwd_err = 0;
    while (!*stop) {
        struct _msg_info info;
        rcvid_t rcvid = MsgReceive(chid, &msg, sizeof msg, &info);
        if (rcvid == -1) {
            continue;
        }
        if (rcvid > 0 && !ipc_client_ok(&info, "actuator_drv")) {
            MsgError(rcvid, EPERM); /* ISO-2: not a legitimate client */
            continue;
        }
        if (ipc_handle_system(rcvid, &msg) || rcvid == 0) {
            continue;
        }
        if (msg.type != CANARY_MSG_ACT_CMD) {
            MsgError(rcvid, ENOSYS);
            continue;
        }
        if (ipc_refuse_short(rcvid, &info, sizeof(canary_act_cmd_t))) continue;
        const canary_act_cmd_t *cmd = (const canary_act_cmd_t *)&msg;
        canary_act_rep_t rep = {0, cmd->seq, cmd->u};
        plant_connect();
        if (g_plant == -1) {
            rep.status = ENOTCONN;
        } else {
            canary_plant_cmd_t pc = {CANARY_MSG_PLANT_CMD, cmd->mode, cmd->seq, cmd->u};
            canary_status_rep_t prep;
            if (ipc_send_deadline(g_plant, &pc, sizeof pc, &prep, sizeof prep, PLANT_DEADLINE_NS) == -1) {
                int e = errno;
                rep.status = e;
                if (fwd_err++ % 100 == 0) LOGW("actuator: plant link error %d (%llu total)", e, (unsigned long long)fwd_err);
                if (e == ESRCH || e == EBADF) {
                    name_close(g_plant);
                    g_plant = -1;
                }
            }
        }
        MsgReply(rcvid, EOK, &rep, sizeof rep);
    }
    name_detach(att, 0);
    return 0;
}
