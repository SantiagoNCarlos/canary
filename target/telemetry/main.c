/*
 * telemetry - stream Canary state to the host dashboard over UDP (TEL-1).
 *
 * Runs at SCHED_FIFO 10 (lowest of the system), reads the plant and
 * supervisor shared memory with the bounded seqlock (never blocks a writer)
 * and sends one text datagram per period (default 50 Hz) to 10.0.2.2:5555,
 * which is the macOS host as seen from the QEMU user-mode network.
 *
 * Datagram (one line, space separated key=value, version tag first):
 *   CNRY1 seq= t_ns= tick= pflags= x= xd= th= thd= u_kick= stick= mode=
 *   u_safe= u_ai= u_applied= miss_safe= miss_ai= miss_act= per_max_us=
 *   loop_max_us= sw_tick=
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

    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock == -1) {
        fprintf(stderr, "telemetry: socket: %s\n", strerror(errno));
        return 1;
    }
    struct sockaddr_in dst;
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
    const canary_shm_t *ps = NULL, *ss = NULL;
    canary_plant_state_t p;
    canary_sup_metrics_t s;
    memset(&p, 0, sizeof p);
    memset(&s, 0, sizeof s);
    uint64_t seq = 0, send_err = 0;
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    char buf[640];

    while (!*stop) {
        next.tv_nsec += (long)period;
        while (next.tv_nsec >= 1000000000L) {
            next.tv_nsec -= 1000000000L;
            next.tv_sec++;
        }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);

        if (ps == NULL) ps = ipc_shm_open_ro(CANARY_SHM_PLANT);
        if (ss == NULL) ss = ipc_shm_open_ro(CANARY_SHM_SUP);
        if (ps) canary_seq_read(ps, &p, sizeof p, 8);
        if (ss) canary_seq_read(ss, &s, sizeof s, 8);

        int n = snprintf(buf, sizeof buf,
                         "CNRY1 seq=%llu t_ns=%llu tick=%llu pflags=%u x=%.5f xd=%.5f th=%.5f thd=%.5f "
                         "u_kick=%.3f stick=%llu mode=%u u_safe=%.4f u_ai=%.4f u_applied=%.4f "
                         "miss_safe=%llu miss_ai=%llu miss_act=%llu per_max_us=%.1f loop_max_us=%.1f sw_tick=%llu\n",
                         (unsigned long long)seq++, (unsigned long long)rt_now_ns(), (unsigned long long)p.tick,
                         (unsigned)p.flags, p.x[0], p.x[1], p.x[2], p.x[3], p.u_kick, (unsigned long long)s.tick,
                         (unsigned)s.mode, s.u_safe, s.u_ai, s.u_applied, (unsigned long long)s.miss_safe,
                         (unsigned long long)s.miss_ai, (unsigned long long)s.miss_act, s.period_max_ns / 1e3,
                         s.loop_max_ns / 1e3, (unsigned long long)s.switch_tick);
        if (n > 0 && sendto(sock, buf, (size_t)n, MSG_DONTWAIT, (struct sockaddr *)&dst, sizeof dst) == -1) {
            if (send_err++ % 500 == 0) LOGW("telemetry: sendto: %s (%llu errors)", strerror(errno), (unsigned long long)send_err);
        }
    }
    close(sock);
    return 0;
}
