/*
 * telemetry - stream Canary state to the host dashboard over UDP (TEL-1).
 *
 * Runs at SCHED_FIFO 10 (lowest of the system), reads the plant and
 * supervisor shared memory with the bounded seqlock (never blocks a writer)
 * and sends one text datagram per period (default 50 Hz) to 10.0.2.2:5555,
 * which is the macOS host as seen from the QEMU user-mode network.
 *
 * Datagrams (one line, space separated key=value, version tag first; HOST-1):
 *   CNRY3 seq= t_ns= tick= pflags= x= xd= th= thd= u_kick= kick_n= kick_f= kick_tick=
 *         stick= mode= life= act= sby= V= in_env= u_safe= u_ai= u_applied= u_shadow=
 *         sh= sh_state= sh_live= sh_ok= sh_n= sw= promo= rb= ga= gb= gc= pf= v1=
 *         per_max_us= loop_max_us= evn=
 *     the state, once per period. Versions are "-" when empty; kick_n counts
 *     the kicks the plant received (kick_tick: plant tick of the last one).
 *   CNRYE ring=s|e idx= tick= stick= t_ns= type= rule= bits= val= ver=
 *     one per event of the supervisor (s) or eval (e) ring, sent when it
 *     appears; idx is its position in the ring's history, tick the supervisor
 *     tick it happened in, stick the supervisor tick at sending. Besides,
 *     every period one event of each ring's window (the last CANARY_EV_N) is
 *     sent again, round robin, so a lost datagram does not lose an event and
 *     a dashboard started late still gets the whole window within 0.3 s (the
 *     receiver ignores a ring/idx/tick it already has).
 *     The state datagram used to carry only the newest event, so two events
 *     in the same period lost one of them.
 *
 * Usage: telemetry [-h host] [-p port] [-r rate_hz]
 *
 * sendto() is called with MSG_DONTWAIT so a full socket buffer drops a
 * sample instead of blocking.
 *
 * Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
 */
#include <arpa/inet.h>
#include <errno.h>
#include <math.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "canary_msg.h"
#include "canary_shm.h"
#include "ipc.h"
#include "log.h"
#include "params.h"
#include "rt.h"

#define EV_MAX_PER_PERIOD 8 /* bounded work per period; the rest goes next period */

static int sock;
static struct sockaddr_in dst;
static uint64_t send_err;

static void send_line(const char *buf, int n)
{
    if (n > 0 && sendto(sock, buf, (size_t)n, MSG_DONTWAIT, (const struct sockaddr *)&dst, sizeof dst) == -1) {
        if (send_err++ % 500 == 0) LOGW("telemetry: sendto: %s (%llu errors)", strerror(errno), (unsigned long long)send_err);
    }
}

static void send_event(char ring, uint32_t idx, const canary_event_t *ev, uint64_t stick)
{
    char buf[256];
    int n = snprintf(buf, sizeof buf, "CNRYE ring=%c idx=%u tick=%llu stick=%llu t_ns=%llu type=%u rule=%u bits=%u val=%.2f ver=%s\n",
                     ring, (unsigned)idx, (unsigned long long)ev->tick, (unsigned long long)stick,
                     (unsigned long long)rt_now_ns(), (unsigned)ev->type, (unsigned)ev->rule, (unsigned)ev->bits,
                     ev->value, ev->ver[0] ? ev->ver : "-");
    send_line(buf, n);
}

/* new events of one ring since *sent (reset when the ring restarts: a new supervisor) */
static void send_events(char ring, const canary_events_t *r, uint32_t *sent, uint64_t stick, uint64_t rr)
{
    if (r->count < *sent) *sent = 0;
    if (r->count - *sent > CANARY_EV_N) *sent = r->count - CANARY_EV_N;
    for (int k = 0; k < EV_MAX_PER_PERIOD && *sent < r->count; k++, (*sent)++)
        send_event(ring, *sent, &r->ev[*sent % CANARY_EV_N], stick);
    /* events already sent whose slot has not been reused (a backlog of unsent ones takes slots) */
    const uint32_t room = CANARY_EV_N - (r->count - *sent);
    const uint32_t win = *sent < room ? *sent : room;
    if (win) {
        const uint32_t i = *sent - 1 - (uint32_t)(rr % win);
        send_event(ring, i, &r->ev[i % CANARY_EV_N], stick);
    }
}

int main(int argc, char **argv)
{
    const char *host = CANARY_TELEMETRY_HOST;
    int port = CANARY_TELEMETRY_PORT;
    int rate = CANARY_TELEMETRY_RATE_HZ;
    int opt;
    while ((opt = getopt(argc, argv, "h:p:r:")) != -1) {
        switch (opt) {
        case 'h': host = optarg; break;
        case 'p': port = atoi(optarg); break;
        case 'r': rate = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: telemetry [-h host] [-p port] [-r rate_hz]\n");
            return 2;
        }
    }
    if (rate < 1 || rate > 200) rate = CANARY_TELEMETRY_RATE_HZ;

    log_init("telemetry");
    volatile int *stop = rt_install_stop_handler();
    int r = rt_set_fifo(CANARY_PRIO_TELEMETRY);
    if (r != 0) fprintf(stderr, "telemetry: SCHED_FIFO %d: %s\n", CANARY_PRIO_TELEMETRY, strerror(r));

    sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock == -1) {
        fprintf(stderr, "telemetry: socket: %s\n", strerror(errno));
        return 1;
    }
    memset(&dst, 0, sizeof dst);
    dst.sin_family = AF_INET;
    dst.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &dst.sin_addr) != 1) {
        fprintf(stderr, "telemetry: bad host %s\n", host);
        return 2;
    }
    fprintf(stderr, "telemetry: sending to %s:%d at %d Hz\n", host, port, rate);
    LOGI("telemetry: %s:%d at %d Hz", host, port, rate);

    const uint64_t period = 1000000000ull / (uint64_t)rate;
    const canary_shm_t *ps = NULL, *ss = NULL, *es = NULL;
    static canary_plant_state_t p;
    static canary_sup_metrics_t s;
    static canary_eval_metrics_t e;
    uint64_t seq = 0;
    uint32_t sent_s = 0, sent_e = 0;
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    char buf[1024];

    while (!*stop) {
        next.tv_nsec += (long)period;
        while (next.tv_nsec >= 1000000000L) {
            next.tv_nsec -= 1000000000L;
            next.tv_sec++;
        }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);

        if (ps == NULL) ps = ipc_shm_open_ro(CANARY_SHM_PLANT);
        if (ss == NULL) ss = ipc_shm_open_ro(CANARY_SHM_SUP);
        if (es == NULL) es = ipc_shm_open_ro(CANARY_SHM_EVAL);
        if (ps) canary_seq_read(ps, &p, sizeof p, 8);
        if (ss) canary_seq_read(ss, &s, sizeof s, 8);
        if (es) canary_seq_read(es, &e, sizeof e, 8);

#define V_(str) ((str)[0] ? (str) : "-")
        int n = snprintf(buf, sizeof buf,
                         "CNRY3 seq=%llu t_ns=%llu tick=%llu pflags=%u x=%.5f xd=%.5f th=%.5f thd=%.5f u_kick=%.3f "
                         "kick_n=%llu kick_f=%.2f kick_tick=%llu "
                         "stick=%llu mode=%u life=%u act=%s sby=%s V=%.2f in_env=%u u_safe=%.4f u_ai=%.4f u_applied=%.4f "
                         "u_shadow=%.4f sh=%s sh_state=%u sh_live=%llu sh_ok=%llu sh_n=%llu sw=%llu promo=%llu rb=%llu "
                         "ga=%llu gb=%llu gc=%llu pf=%llu v1=%llu per_max_us=%.1f loop_max_us=%.1f evn=%u\n",
                         (unsigned long long)seq++, (unsigned long long)rt_now_ns(), (unsigned long long)p.tick,
                         (unsigned)p.flags, p.x[0], p.x[1], p.x[2], p.x[3], p.u_kick, (unsigned long long)p.kick_count,
                         p.kick_force, (unsigned long long)p.kick_tick, (unsigned long long)s.tick,
                         (unsigned)s.mode, (unsigned)s.life, V_(s.active_ver), V_(s.standby_ver), s.v_now,
                         (unsigned)s.in_env, s.u_safe, s.u_ai, s.u_applied,
                         e.shadow_state == CANARY_SHADOW_EVAL ? e.u_shadow : NAN, V_(e.shadow_ver), (unsigned)e.shadow_state,
                         (unsigned long long)e.live_n, (unsigned long long)e.rollouts_ok,
                         (unsigned long long)e.rollouts_n, (unsigned long long)s.switches,
                         (unsigned long long)s.promotions, (unsigned long long)s.rollbacks,
                         (unsigned long long)s.guilty[1], (unsigned long long)s.guilty[2], (unsigned long long)s.guilty[3],
                         (unsigned long long)s.platform_faults, (unsigned long long)s.v1_blamed, s.period_max_ns / 1e3,
                         s.loop_max_ns / 1e3, s.events.count + e.events.count);
#undef V_
        send_line(buf, n);
        if (ss) send_events('s', &s.events, &sent_s, s.tick, seq);
        if (es) send_events('e', &e.events, &sent_e, s.tick, seq);
    }
    close(sock);
    return 0;
}
