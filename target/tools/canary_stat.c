/*
 * canary_stat - print the plant state, supervisor metrics, shadow evaluation
 * and the last events from shared memory (the same text as
 * /dev/canary/status, MM-1; target/lib/status.c).
 *
 * Usage: canary_stat [-w seconds] [-e events]
 *   -w: wait and also print the plant and supervisor tick rates
 *   -e: number of events to list (default 12, 0 = none)
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "canary_msg.h"
#include "canary_shm.h"
#include "ipc.h"
#include "rt.h"
#include "status.h"

static char g_buf[16384];

static int ticks(const char *name, int is_plant, uint64_t *out)
{
    const canary_shm_t *s = ipc_shm_open_ro(name);
    canary_plant_state_t p;
    canary_sup_metrics_t m;
    int ok = -1;
    if (s && is_plant && canary_seq_read(s, &p, sizeof p, 100) == 0) {
        *out = p.tick;
        ok = 0;
    } else if (s && !is_plant && canary_seq_read(s, &m, sizeof m, 100) == 0) {
        *out = m.tick;
        ok = 0;
    }
    if (s) ipc_shm_close_ro(s);
    return ok;
}

int main(int argc, char **argv)
{
    int wait_s = 0, n_ev = 12, opt;
    while ((opt = getopt(argc, argv, "w:e:")) != -1) {
        if (opt == 'w') wait_s = atoi(optarg);
        if (opt == 'e') n_ev = atoi(optarg);
    }
    uint64_t p0 = 0, s0 = 0, p1 = 0, s1 = 0;
    uint64_t t0 = rt_now_ns();
    int hp = ticks(CANARY_SHM_PLANT, 1, &p0) == 0, hs = ticks(CANARY_SHM_SUP, 0, &s0) == 0;
    if (wait_s > 0) sleep((unsigned)wait_s);
    double dt = (double)(rt_now_ns() - t0) / 1e9;
    status_format(g_buf, sizeof g_buf, n_ev);
    fputs(g_buf, stdout);
    if (wait_s > 0) {
        if (hp && ticks(CANARY_SHM_PLANT, 1, &p1) == 0) printf("plant: rate=%.1f Hz over %.1f s\n", (double)(p1 - p0) / dt, dt);
        if (hs && ticks(CANARY_SHM_SUP, 0, &s1) == 0) printf("supervisor: rate=%.1f Hz over %.1f s\n", (double)(s1 - s0) / dt, dt);
    }
    return 0;
}
