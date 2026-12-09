/*
 * canary_udprx - minimal UDP receiver used to check telemetry on the target
 * itself (the image has no nc). Prints the first datagrams and a rate.
 *
 * Usage: canary_udprx [-p port] [-n count] [-t seconds] [-a]
 *   -a: print every datagram (record telemetry on the target, e.g. for
 *       host/dashboard/dashboard.py --replay)
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "rt.h"

int main(int argc, char **argv)
{
    int port = 5555, count = 100, secs = 5, all = 0, opt;
    while ((opt = getopt(argc, argv, "p:n:t:a")) != -1) {
        if (opt == 'a') all = 1;
        if (opt == 'p') port = atoi(optarg);
        else if (opt == 'n') count = atoi(optarg);
        else if (opt == 't') secs = atoi(optarg);
    }
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (s == -1 || bind(s, (struct sockaddr *)&a, sizeof a) == -1) {
        fprintf(stderr, "canary_udprx: %s\n", strerror(errno));
        return 1;
    }
    struct timeval tv = {1, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char buf[2048];
    int got = 0;
    uint64_t t0 = rt_now_ns(), first = 0, last = 0;
    while (got < count && rt_now_ns() - t0 < (uint64_t)secs * 1000000000ull) {
        ssize_t n = recv(s, buf, sizeof buf - 1, 0);
        if (n <= 0) continue;
        buf[n] = 0;
        last = rt_now_ns();
        if (got == 0) first = last;
        if (got < 2 || all) fputs(buf, stdout);
        got++;
    }
    double dt = (double)(last - first) / 1e9;
    printf("received %d datagrams, rate %.1f Hz\n", got, got > 1 && dt > 0 ? (got - 1) / dt : 0.0);
    return got > 0 ? 0 : 1;
}
