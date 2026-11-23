/*
 * canary_stat - print the plant state and supervisor metrics from shared
 * memory (used by `make status` until /dev/canary/status exists, MM-1).
 *
 * Usage: canary_stat [-w seconds]   (-w: wait and print the delta rate too)
 *
 * Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "canary_msg.h"
#include "canary_shm.h"
#include "ipc.h"
#include "params.h"
#include "rt.h"

static const char *mode_name(uint32_t m)
{
    switch (m) {
    case CANARY_MODE_AI: return "AI";
    case CANARY_MODE_SAFE: return "SAFE";
    case CANARY_MODE_PROBATION: return "PROBATION";
    case CANARY_MODE_ESTOP: return "ESTOP";
    default: return "?";
    }
}

int main(int argc, char **argv)
{
    int wait_s = 0, opt;
    while ((opt = getopt(argc, argv, "w:")) != -1) {
        if (opt == 'w') wait_s = atoi(optarg);
    }
    const canary_shm_t *ps = ipc_shm_open_ro(CANARY_SHM_PLANT);
    const canary_shm_t *ss = ipc_shm_open_ro(CANARY_SHM_SUP);
    canary_plant_state_t p0 = {0}, p;
    canary_sup_metrics_t s0 = {0}, s;
    uint64_t t0 = rt_now_ns();
    if (ps) canary_seq_read(ps, &p0, sizeof p0, 100);
    if (ss) canary_seq_read(ss, &s0, sizeof s0, 100);
    if (wait_s > 0) sleep((unsigned)wait_s);
    double dt = (double)(rt_now_ns() - t0) / 1e9;

    if (ps && canary_seq_read(ps, &p, sizeof p, 100) == 0) {
        printf("plant: tick=%llu x=%+.4f xd=%+.4f theta=%+.4f thd=%+.4f u_cmd=%+.3f u_kick=%+.2f flags=%s%s%s%s cmds=%llu stale_ticks=%llu\n",
               (unsigned long long)p.tick, p.x[0], p.x[1], p.x[2], p.x[3], p.u_cmd, p.u_kick,
               p.flags ? "" : "OK", (p.flags & CANARY_PLANT_F_STALE) ? "STALE " : "",
               (p.flags & CANARY_PLANT_F_CRASHED) ? "CRASHED " : "", (p.flags & CANARY_PLANT_F_KICK) ? "KICK" : "",
               (unsigned long long)p.cmd_count, (unsigned long long)p.stale_ticks);
        if (wait_s > 0) printf("plant: rate=%.1f Hz over %.1f s\n", (double)(p.tick - p0.tick) / dt, dt);
    } else {
        printf("plant: (no shm %s)\n", CANARY_SHM_PLANT);
    }
    if (ss && canary_seq_read(ss, &s, sizeof s, 100) == 0) {
        double mean = s.period_n ? (double)s.period_sum_ns / (double)s.period_n / 1e3 : 0.0;
        printf("supervisor: tick=%llu mode=%s u_safe=%+.3f u_ai=%+.3f u_applied=%+.3f\n",
               (unsigned long long)s.tick, mode_name(s.mode), s.u_safe, s.u_ai, s.u_applied);
        printf("supervisor: period_us mean=%.1f min=%.1f max=%.1f overruns=%llu loop_max_us=%.1f\n", mean,
               s.period_min_ns / 1e3, s.period_max_ns / 1e3, (unsigned long long)s.overrun_ticks, s.loop_max_ns / 1e3);
        printf("supervisor: rtt_max_us safe=%.1f ai=%.1f act=%.1f misses safe=%llu ai=%llu act=%llu ai_fallback_ticks=%llu switch_tick=%llu stale_state=%llu\n",
               s.safe_rtt_max_ns / 1e3, s.ai_rtt_max_ns / 1e3, s.act_rtt_max_ns / 1e3,
               (unsigned long long)s.miss_safe, (unsigned long long)s.miss_ai, (unsigned long long)s.miss_act,
               (unsigned long long)s.ai_fallbacks, (unsigned long long)s.switch_tick,
               (unsigned long long)s.stale_state);
        printf("supervisor: V(x)=%.3f (c_in=%.1f c_max=%.1f) viol V1=%llu V2=%llu V3=%llu V4=%llu last_viol=0x%x switch_reason=0x%x recover_tick=%llu switches=%llu\n",
               s.v_now, CANARY_LQR_C_IN, CANARY_LQR_C_MAX, (unsigned long long)s.viol[0], (unsigned long long)s.viol[1],
               (unsigned long long)s.viol[2], (unsigned long long)s.viol[3], s.last_viol, s.switch_reason,
               (unsigned long long)s.recover_tick, (unsigned long long)s.switches);
        if (wait_s > 0) printf("supervisor: rate=%.1f Hz over %.1f s\n", (double)(s.tick - s0.tick) / dt, dt);
    } else {
        printf("supervisor: (no shm %s)\n", CANARY_SHM_SUP);
    }
    return 0;
}
