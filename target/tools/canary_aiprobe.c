/*
 * canary_aiprobe - send states to a running AI instance over message passing
 * and print its answers (AI-3 acceptance: compare with Python).
 *
 * Usage: canary_aiprobe -n <ver> [-t] < states.txt   (lines "x xd th thd")
 *   -t  set the TWIN flag on every request
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/dispatch.h>

#include "canary_msg.h"
#include "ipc.h"

int main(int argc, char **argv)
{
    const char *ver = "v2";
    int twin = 0, opt;
    while ((opt = getopt(argc, argv, "n:t")) != -1) {
        if (opt == 'n') ver = optarg;
        else if (opt == 't') twin = 1;
    }
    char name[64];
    snprintf(name, sizeof name, "%s%s", CANARY_NAME_AI_PREFIX, ver);
    int coid = name_open(name, 0);
    if (coid == -1) {
        fprintf(stderr, "canary_aiprobe: name_open(%s): %s\n", name, strerror(errno));
        return 1;
    }
    canary_ctrl_req_t req = {CANARY_MSG_CTRL_REQ, twin ? CANARY_CTRL_F_TWIN : 0, 0, {0, 0, 0, 0}};
    canary_ctrl_rep_t rep;
    while (scanf("%lf %lf %lf %lf", &req.x[0], &req.x[1], &req.x[2], &req.x[3]) == 4) {
        req.seq++;
        if (ipc_send_deadline(coid, &req, sizeof req, &rep, sizeof rep, 50000000ull) == -1) {
            fprintf(stderr, "canary_aiprobe: request %u: %s\n", (unsigned)req.seq, strerror(errno));
            return 1;
        }
        printf("%.9g\n", rep.u);
    }
    name_close(coid);
    return 0;
}
