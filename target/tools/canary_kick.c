/*
 * canary_kick - send a force impulse to plant_sim (PLT-4 helper; the
 * /dev/canary/kick path arrives with MM-1).
 *
 * Usage: canary_kick <newtons> [duration_ms=100]
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>

#include "canary_msg.h"
#include "ipc.h"

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: canary_kick <newtons> [duration_ms]\n");
        return 2;
    }
    canary_plant_kick_t k = {CANARY_MSG_PLANT_KICK, 0, argc > 2 ? (uint32_t)atoi(argv[2]) : 100u, atof(argv[1])};
    int coid = name_open(CANARY_NAME_PLANT, 0);
    if (coid == -1) {
        fprintf(stderr, "canary_kick: name_open(%s): %s\n", CANARY_NAME_PLANT, strerror(errno));
        return 1;
    }
    canary_status_rep_t rep;
    if (ipc_send_deadline(coid, &k, sizeof k, &rep, sizeof rep, 100000000ull) == -1) {
        fprintf(stderr, "canary_kick: %s\n", strerror(errno));
        return 1;
    }
    printf("kick %.2f N for %u ms sent\n", k.force, (unsigned)k.duration_ms);
    name_close(coid);
    return 0;
}
