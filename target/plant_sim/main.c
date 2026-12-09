/*
 * plant_sim - the simulated physical world (PLT-2, PLT-3, PLT-4 basic, PLT-5).
 *
 * A 10 ms periodic pulse timer drives the cart-pole: each tick integrates the
 * nonlinear dynamics with 10 RK4 substeps, holding the last commanded force
 * (zero-order hold), and publishes the state in shared memory (seqlock +
 * timestamp). Commands arrive as messages from actuator_drv on the same
 * channel as the timer pulses, so one thread serializes everything.
 *
 *   - stale command (> stale_ns without CANARY_MSG_PLANT_CMD): u = 0, flag STALE
 *   - kick (CANARY_MSG_PLANT_KICK): extra force for duration_ms
 *   - physical limits exceeded: flag CRASHED and freeze until a reset
 *   - reset (CANARY_MSG_PLANT_RESET, model_mgr's "reset=1" on
 *     /dev/canary/config): back to the initial state, CRASHED cleared
 *
 * Usage: plant_sim [-x x0] [-t theta0] [-n ticks]
 *   -n: test mode. Run `ticks` ticks, then print the trajectory (one line per
 *       tick) and exit. The trajectory is kept in a static buffer, printing
 *       only happens after the loop.
 *
 * QNX APIs: see target/lib/rt.c (pulse timer) and target/lib/ipc.c
 * (channel / name_attach / shm). MsgReceive / MsgReply:
 *   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/m/msgreceive.html
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/neutrino.h>

#include "canary_msg.h"
#include "canary_shm.h"
#include "cartpole.h"
#include "ipc.h"
#include "log.h"
#include "params.h"
#include "rt.h"

#define TICK_PULSE (_PULSE_CODE_MINAVAIL + 1)
#define MAX_TEST_TICKS 2000

static double g_traj[MAX_TEST_TICKS][4];

typedef struct {
    cp_params_t cp;
    double x[4];
    double x0[4]; /* initial state (-x, -t), restored by a reset */
    double u_cmd;
    uint64_t last_cmd_ns;
    uint32_t cmd_seq;
    uint64_t cmd_count;
    double kick_force;
    int kick_ticks_left;
    uint64_t kick_count, kick_tick;
    uint32_t flags;
    uint64_t tick;
    uint64_t stale_ticks;
    canary_shm_t *shm;
} plant_t;

static void publish(plant_t *p, uint64_t now)
{
    canary_plant_state_t *st = &p->shm->u.plant;
    canary_seq_write_begin(p->shm);
    st->tick = p->tick;
    st->t_ns = now;
    memcpy(st->x, p->x, sizeof p->x);
    st->u_cmd = (p->flags & CANARY_PLANT_F_STALE) ? 0.0 : p->u_cmd;
    st->u_kick = p->kick_ticks_left > 0 ? p->kick_force : 0.0;
    st->flags = p->flags;
    st->cmd_seq = p->cmd_seq;
    st->cmd_count = p->cmd_count;
    st->stale_ticks = p->stale_ticks;
    st->kick_count = p->kick_count;
    st->kick_tick = p->kick_tick;
    st->kick_force = p->kick_force;
    canary_seq_write_end(p->shm);
}

static void on_tick(plant_t *p)
{
    const uint64_t now = rt_now_ns();
    double u = p->u_cmd;

    if (p->last_cmd_ns == 0 || now - p->last_cmd_ns > (uint64_t)CANARY_TIMING_STALE_NS) {
        if (!(p->flags & CANARY_PLANT_F_STALE) && p->last_cmd_ns != 0) {
            LOGW("plant: command stale for > %d ms, applying u = 0", CANARY_TIMING_STALE_NS / 1000000);
        }
        p->flags |= CANARY_PLANT_F_STALE;
        p->stale_ticks++;
        u = 0.0;
    } else {
        p->flags &= ~CANARY_PLANT_F_STALE;
    }

    if (p->kick_ticks_left > 0) {
        u += p->kick_force;
        p->kick_ticks_left--;
        p->flags |= CANARY_PLANT_F_KICK;
    } else {
        p->flags &= ~CANARY_PLANT_F_KICK;
    }

    if (!(p->flags & CANARY_PLANT_F_CRASHED)) {
        cp_step(&p->cp, p->x, u, CANARY_PLANT_CONTROL_DT, CANARY_PLANT_SUBSTEPS);
        /* review R14: a non-finite state is a crash too (the tests below are false for NaN) */
        if (!isfinite(p->x[CP_X]) || !isfinite(p->x[CP_XDOT]) || !isfinite(p->x[CP_TH]) || !isfinite(p->x[CP_THDOT]) ||
            fabs(p->x[CP_X]) > CANARY_PLANT_X_LIMIT || fabs(p->x[CP_TH]) > CANARY_PLANT_THETA_LIMIT) {
            p->flags |= CANARY_PLANT_F_CRASHED;
            LOGE("plant: CRASHED at tick %llu x=%.3f theta=%.3f", (unsigned long long)p->tick,
                 p->x[CP_X], p->x[CP_TH]);
        }
    }
    p->tick++;
    publish(p, now);
}

int main(int argc, char **argv)
{
    static plant_t plant;
    plant_t *p = &plant;
    int test_ticks = 0;
    int opt;

    cp_params_default(&p->cp);
    int bad = 0;
    while ((opt = getopt(argc, argv, "x:t:n:")) != -1) {
        switch (opt) {
        /* MISRA 21.7: strtod/strtol instead of atof/atoi; 22.8/22.9: errno
         * cleared before and tested after each call (test options only) */
        case 'x': errno = 0; p->x[CP_X] = strtod(optarg, NULL); bad = errno != 0; break;
        case 't': errno = 0; p->x[CP_TH] = strtod(optarg, NULL); bad = errno != 0; break;
        case 'n': errno = 0; test_ticks = (int)strtol(optarg, NULL, 10); bad = errno != 0; break;
        default: bad = 1; break;
        }
        if (bad) {
            fprintf(stderr, "usage: plant_sim [-x x0] [-t theta0] [-n ticks]\n");
            return 2;
        }
    }
    if (test_ticks > MAX_TEST_TICKS) test_ticks = MAX_TEST_TICKS;
    memcpy(p->x0, p->x, sizeof p->x0);

    log_init("plant_sim");
    volatile int *stop = rt_install_stop_handler();

    p->shm = ipc_shm_create(CANARY_SHM_PLANT);
    if (p->shm == NULL) {
        fprintf(stderr, "plant_sim: shm_open: %s\n", strerror(errno));
        return 1;
    }

    name_attach_t *att = NULL;
    int chid = ipc_server_attach(CANARY_NAME_PLANT, _NTO_CHF_DISCONNECT | _NTO_CHF_COID_DISCONNECT, &att);
    if (chid == -1) {
        fprintf(stderr, "plant_sim: name_attach(%s): %s\n", CANARY_NAME_PLANT, strerror(errno));
        return 1;
    }
    int r = rt_set_fifo(CANARY_PRIO_PLANT_SIM);
    if (r != 0) {
        fprintf(stderr, "plant_sim: SCHED_FIFO %d: %s\n", CANARY_PRIO_PLANT_SIM, strerror(r));
    }

    timer_t tid;
    int tcoid;
    if (rt_periodic_pulse_timer(chid, TICK_PULSE, CANARY_PRIO_PLANT_SIM, CANARY_TIMING_PERIOD_NS, &tid, &tcoid) != 0) {
        fprintf(stderr, "plant_sim: timer: %s\n", strerror(errno));
        return 1;
    }
    publish(p, rt_now_ns());
    LOGI("plant: started x0=%.3f theta0=%.3f", p->x[CP_X], p->x[CP_TH]);
    fprintf(stderr, "plant_sim: running (prio %d)\n", CANARY_PRIO_PLANT_SIM);

    ipc_rxbuf_t msg;
    while (!*stop) {
        struct _msg_info info;
        rcvid_t rcvid = MsgReceive(chid, &msg, sizeof msg, &info);
        if (rcvid == -1) {
            continue; /* EINTR on SIGTERM: loop condition handles it */
        }
        if (rcvid > 0 && !ipc_client_ok(&info, "plant_sim")) {
            MsgError(rcvid, EPERM); /* ISO-2: not a legitimate client */
            continue;
        }
        if (ipc_handle_system(rcvid, &msg)) {
            continue;
        }
        if (rcvid == 0) {
            if (msg.pulse.code == TICK_PULSE) {
                on_tick(p);
                if (test_ticks > 0) {
                    memcpy(g_traj[p->tick - 1], p->x, sizeof p->x);
                    if ((int)p->tick >= test_ticks) break;
                }
            }
            continue;
        }
        switch (msg.type) {
        case CANARY_MSG_PLANT_CMD: {
            if (ipc_refuse_short(rcvid, &info, sizeof(canary_plant_cmd_t))) break;
            const canary_plant_cmd_t *c = (const canary_plant_cmd_t *)&msg;
            double u = c->u;
            if (!isfinite(u)) u = 0.0;
            if (u > CANARY_PLANT_U_MAX) u = CANARY_PLANT_U_MAX;
            if (u < -CANARY_PLANT_U_MAX) u = -CANARY_PLANT_U_MAX;
            p->u_cmd = u;
            p->cmd_seq = c->seq;
            p->cmd_count++;
            p->last_cmd_ns = rt_now_ns();
            canary_status_rep_t rep = {0, 0};
            MsgReply(rcvid, EOK, &rep, sizeof rep);
            break;
        }
        case CANARY_MSG_PLANT_KICK: {
            if (ipc_refuse_short(rcvid, &info, sizeof(canary_plant_kick_t))) break;
            const canary_plant_kick_t *k = (const canary_plant_kick_t *)&msg;
            /* review R14: finite and bounded (a huge force would make the state NaN) */
            double f = isfinite(k->force) ? k->force : 0.0;
            if (f > CANARY_KICK_F_MAX) f = CANARY_KICK_F_MAX;
            if (f < -CANARY_KICK_F_MAX) f = -CANARY_KICK_F_MAX;
            p->kick_force = f;
            p->kick_ticks_left = (int)((k->duration_ms + 9u) / 10u);
            p->kick_count++;
            p->kick_tick = p->tick;
            LOGI("plant: kick %.2f N for %u ms", p->kick_force, (unsigned)k->duration_ms);
            canary_status_rep_t rep = {0, 0};
            MsgReply(rcvid, EOK, &rep, sizeof rep);
            break;
        }
        case CANARY_MSG_PLANT_RESET: {
            if (ipc_refuse_short(rcvid, &info, sizeof(canary_plant_reset_t))) break;
            memcpy(p->x, p->x0, sizeof p->x);
            p->u_cmd = 0.0;
            p->kick_ticks_left = 0;
            p->flags &= ~(CANARY_PLANT_F_CRASHED | CANARY_PLANT_F_KICK);
            LOGW("plant: reset at tick %llu (x=%.3f theta=%.3f)", (unsigned long long)p->tick, p->x[CP_X],
                 p->x[CP_TH]);
            canary_status_rep_t rep = {0, 0};
            MsgReply(rcvid, EOK, &rep, sizeof rep);
            break;
        }
        default:
            MsgError(rcvid, ENOSYS);
            break;
        }
    }

    timer_delete(tid);
    name_detach(att, 0);
    LOGI("plant: stopped at tick %llu", (unsigned long long)p->tick);
    if (test_ticks > 0) {
        for (int i = 0; i < (int)p->tick && i < test_ticks; i++) {
            printf("%d %.17g %.17g %.17g %.17g\n", i + 1, g_traj[i][0], g_traj[i][1], g_traj[i][2], g_traj[i][3]);
        }
    }
    return 0;
}
