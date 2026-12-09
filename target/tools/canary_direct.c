/*
 * canary_direct - HOST-2: the "no Canary" baseline for the video. One AI
 * model drives the actuator directly, with no supervisor: every 10 ms it
 * reads the plant state, asks canary/ai/<ver> for u and sends u to the
 * actuator. No validation, no ctrl_safe, no fallback. If the model does not
 * reply within D_ai the previous u is kept (what a naive integration does).
 *
 * To be visible on the dashboard it publishes the same /canary_sup metrics
 * the supervisor would (mode AI, active=<ver>, u_ai = u_applied), so it must
 * never run together with the supervisor (canary_start.sh NOCANARY=<ver>
 * starts it instead of supervisor, ctrl_safe and blackbox).
 *
 * On SIGTERM it prints: ticks, AI timeouts, the first plant tick with
 * |theta| > pi/2 (the pole is down) and the largest |theta| seen.
 *
 * Usage: canary_direct [-a ver]          (default v4)
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <time.h>
#include <unistd.h>

#include "canary_msg.h"
#include "canary_shm.h"
#include "ipc.h"
#include "params.h"
#include "rt.h"

#define TICK_PULSE (_PULSE_CODE_MINAVAIL + 1)

int main(int argc, char **argv)
{
    const char *ver = "v4";
    int opt;
    while ((opt = getopt(argc, argv, "a:")) != -1) {
        if (opt == 'a') ver = optarg;
        else {
            fprintf(stderr, "usage: canary_direct [-a ver]\n");
            return 2;
        }
    }
    volatile int *stop = rt_install_stop_handler();
    char ai_name[64];
    snprintf(ai_name, sizeof ai_name, "%s%s", CANARY_NAME_AI_PREFIX, ver);
    int ai = name_open(ai_name, 0);
    int act = name_open(CANARY_NAME_ACTUATOR, 0);
    if (ai == -1 || act == -1) {
        fprintf(stderr, "canary_direct: name_open %s: %s\n", ai == -1 ? ai_name : CANARY_NAME_ACTUATOR, strerror(errno));
        return 1;
    }
    const canary_shm_t *ps = NULL;
    for (int i = 0; i < 50 && ps == NULL; i++) {
        ps = ipc_shm_open_ro(CANARY_SHM_PLANT);
        if (ps == NULL) usleep(100000);
    }
    canary_shm_t *ss = ipc_shm_create(CANARY_SHM_SUP);
    if (ps == NULL || ss == NULL) {
        fprintf(stderr, "canary_direct: shm: %s\n", strerror(errno));
        return 1;
    }
    int chid = ChannelCreate(_NTO_CHF_PRIVATE);
    if (chid == -1) {
        fprintf(stderr, "canary_direct: ChannelCreate: %s\n", strerror(errno));
        return 1;
    }
    int r = rt_set_fifo(CANARY_PRIO_SUPERVISOR);
    if (r != 0) fprintf(stderr, "canary_direct: SCHED_FIFO %d: %s\n", CANARY_PRIO_SUPERVISOR, strerror(r));
    timer_t tid;
    int tcoid;
    uint64_t t0;
    if (rt_periodic_pulse_timer_abs(chid, TICK_PULSE, CANARY_PRIO_SUPERVISOR, CANARY_TIMING_PERIOD_NS, &tid, &tcoid,
                                    &t0) != 0) {
        fprintf(stderr, "canary_direct: timer: %s\n", strerror(errno));
        return 1;
    }
    fprintf(stderr, "canary_direct: %s drives the actuator directly, no supervisor\n", ai_name);

    static canary_sup_metrics_t m; /* zeroed; only the fields the dashboard draws are set */
    snprintf(m.active_ver, sizeof m.active_ver, "%s", ver);
    m.mode = CANARY_MODE_AI;
    canary_plant_state_t p;
    double u = 0.0, th_max = 0.0;
    uint64_t ticks = 0, timeouts = 0, fell_tick = 0;
    uint32_t seq = 0;
    struct _pulse pulse;
    while (!*stop) {
        if (MsgReceivePulse(chid, &pulse, sizeof pulse, NULL) == -1 || pulse.code != TICK_PULSE) continue;
        if (canary_seq_read(ps, &p, sizeof p, 8) != 0) continue;
        canary_ctrl_req_t rq = {.type = CANARY_MSG_CTRL_REQ, .seq = ++seq};
        memcpy(rq.x, p.x, sizeof rq.x);
        canary_ctrl_rep_t rp;
        if (ipc_send_deadline(ai, &rq, sizeof rq, &rp, sizeof rp, CANARY_TIMING_D_AI_NS) == -1 || rp.status != 0)
            timeouts++;
        else
            u = rp.u;
        canary_act_cmd_t c = {.type = CANARY_MSG_ACT_CMD, .mode = CANARY_MODE_AI, .seq = seq, .u = u};
        canary_act_rep_t ar;
        ipc_send_deadline(act, &c, sizeof c, &ar, sizeof ar, CANARY_TIMING_D_ACT_NS);
        ticks++;
        double th = fabs(p.x[2]);
        if (th > th_max) th_max = th;
        if (fell_tick == 0 && th > M_PI / 2) fell_tick = p.tick;
        m.tick = ticks;
        m.u_ai = m.u_applied = u;
        canary_seq_write_begin(ss);
        memcpy(&ss->u.sup, &m, sizeof m);
        canary_seq_write_end(ss);
    }
    timer_delete(tid);
    printf("canary_direct: %s ticks=%llu ai_timeouts=%llu fell_tick=%llu max_abs_theta=%.3f rad\n", ver,
           (unsigned long long)ticks, (unsigned long long)timeouts, (unsigned long long)fell_tick, th_max);
    return 0;
}
