/*
 * ctrl_ai - the untrusted AI controller: MLP inference served over QNX
 * message passing, one process per model version (AI-3).
 *
 * At start-up it reads and validates the .cnry file (magic, version,
 * dimensions, CRC-32, finite values; common/cnry.c) and refuses to run if it
 * does not validate. It then serves canary/ai/<ver>: every
 * CANARY_MSG_CTRL_REQ (live, or with CANARY_CTRL_F_TWIN for digital-twin
 * rollouts; the MLP is stateless so both are answered the same way) gets
 * u = MLP(x). Inference is bounded and allocation-free.
 *
 * Channel: created with _NTO_CHF_FIXED_PRIORITY, so the receiving thread does
 * NOT inherit the supervisor's priority (55) and a hung model keeps spinning
 * at 20 (QNX-3), and without _NTO_CHF_UNBLOCK, so the supervisor's
 * TimerTimeout always unblocks it (docs/evidence/2026-11-23_sup2_hang.md).
 *
 * Usage: ctrl_ai -m <model.cnry> -n <ver>
 *
 * Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/neutrino.h>

#include "canary_msg.h"
#include "cnry.h"
#include "ipc.h"
#include "log.h"
#include "params.h"
#include "rt.h"

#define MAX_FILE (256 * 1024)

static uint8_t g_file[MAX_FILE];
static cnry_model_t g_model;

static int load_model(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        fprintf(stderr, "ctrl_ai: %s: %s\n", path, strerror(errno));
        return -1;
    }
    size_t n = fread(g_file, 1, sizeof g_file, f);
    int more = fgetc(f) != EOF;
    fclose(f);
    if (more) {
        fprintf(stderr, "ctrl_ai: %s: larger than %d bytes\n", path, MAX_FILE);
        return -1;
    }
    int r = cnry_parse(g_file, n, 4, 1, &g_model);
    if (r != CNRY_OK) {
        fprintf(stderr, "ctrl_ai: %s: invalid model: %s\n", path, cnry_strerror(r));
        LOGE("ctrl_ai: %s rejected: %s", path, cnry_strerror(r));
        return -1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *path = NULL, *ver = NULL;
    int opt;
    while ((opt = getopt(argc, argv, "m:n:")) != -1) {
        if (opt == 'm') path = optarg;
        else if (opt == 'n') ver = optarg;
    }
    if (path == NULL || ver == NULL || strlen(ver) > 16) {
        fprintf(stderr, "usage: ctrl_ai -m <model.cnry> -n <ver>\n");
        return 2;
    }
    log_init("ctrl_ai");
    if (load_model(path) != 0) {
        return 1;
    }

    char name[64];
    snprintf(name, sizeof name, "%s%s", CANARY_NAME_AI_PREFIX, ver);
    volatile int *stop = rt_install_stop_handler();
    name_attach_t *att = NULL;
    int chid = ipc_server_attach(name, _NTO_CHF_DISCONNECT | _NTO_CHF_COID_DISCONNECT | _NTO_CHF_FIXED_PRIORITY, &att);
    if (chid == -1) {
        fprintf(stderr, "ctrl_ai: name_attach(%s): %s\n", name, strerror(errno));
        return 1;
    }
    int r = rt_set_fifo(CANARY_PRIO_CTRL_AI);
    if (r != 0) fprintf(stderr, "ctrl_ai: SCHED_FIFO %d: %s\n", CANARY_PRIO_CTRL_AI, strerror(r));
    LOGI("ctrl_ai: %s serving %s (%u layers, crc %08x)", ver, name, (unsigned)g_model.n_layers, (unsigned)g_model.crc);
    fprintf(stderr, "ctrl_ai: model %s (crc %08x) serving %s at prio %d\n", path, (unsigned)g_model.crc, name,
            CANARY_PRIO_CTRL_AI);

    ipc_rxbuf_t msg;
    uint64_t served = 0, twin = 0;
    while (!*stop) {
        rcvid_t rcvid = MsgReceive(chid, &msg, sizeof msg, NULL);
        if (rcvid == -1) continue;
        if (ipc_handle_system(rcvid, &msg) || rcvid == 0) continue;
        if (msg.type != CANARY_MSG_CTRL_REQ) {
            MsgError(rcvid, ENOSYS);
            continue;
        }
        const canary_ctrl_req_t *req = (const canary_ctrl_req_t *)&msg;
        canary_ctrl_rep_t rep = {0, req->seq, cnry_eval(&g_model, req->x)};
        MsgReply(rcvid, EOK, &rep, sizeof rep);
        served++;
        if (req->flags & CANARY_CTRL_F_TWIN) twin++;
    }
    name_detach(att, 0);
    LOGI("ctrl_ai: %s stopped after %llu requests (%llu twin)", ver, (unsigned long long)served,
         (unsigned long long)twin);
    return 0;
}
