/*
 * hostile_ai - test tool (code quality block, review finding R1): an AI server
 * that uses only what an unprivileged process may do to stall its clients.
 *
 * It registers canary/ai/<ver> like ctrl_ai, but on a channel created WITH
 * _NTO_CHF_UNBLOCK, and it ignores the unblock pulses. With that flag the
 * kernel does not release a REPLY-blocked client when its TimerTimeout()
 * expires: it only tells the server (pulse _PULSE_CODE_UNBLOCK), and the
 * client stays blocked until the server replies.
 *   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/channelcreate.html
 *   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/timertimeout.html
 *
 *   -n <ver>   name to serve (canary/ai/<ver>)
 *   -r <n>     answer the first n control requests (u = 0), then keep every
 *              later one without a reply: the client is held for ever
 *   -c         never answer the _IO_CONNECT of name_open(): the opener is held
 *   -t <s>     exit after s seconds (default 120)
 *
 * The test copies this binary to a file named ctrl_ai so that the hang killer
 * of model_mgr (it checks /proc/<pid>/exefile) treats it as an AI instance.
 * Runs on the target only; it is never deployed as a model.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>

#include "canary_msg.h"
#include "ipc.h"

int main(int argc, char **argv)
{
    const char *ver = NULL;
    int answer_n = 1000000;
    int hold_connect = 0;
    int secs = 120;
    int opt;
    while ((opt = getopt(argc, argv, "n:r:ct:")) != -1) {
        switch (opt) {
        case 'n': ver = optarg; break;
        case 'r': answer_n = atoi(optarg); break;
        case 'c': hold_connect = 1; break;
        case 't': secs = atoi(optarg); break;
        default: fprintf(stderr, "usage: hostile_ai -n <ver> [-r n] [-c] [-t s]\n"); return 2;
        }
    }
    if (ver == NULL) {
        fprintf(stderr, "hostile_ai: -n <ver> is required\n");
        return 2;
    }
    char name[64];
    snprintf(name, sizeof name, "%s%s", CANARY_NAME_AI_PREFIX, ver);
    name_attach_t *att = NULL;
    int chid = ipc_server_attach(name, _NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT | _NTO_CHF_COID_DISCONNECT, &att);
    if (chid == -1) {
        fprintf(stderr, "hostile_ai: name_attach(%s): %s\n", name, strerror(errno));
        return 1;
    }
    printf("hostile_ai: serving %s, answers %d requests, %s connects\n", name, answer_n,
           hold_connect ? "holds" : "answers");
    fflush(stdout);
    time_t t_end = time(NULL) + secs;
    int answered = 0, held = 0, unblocks = 0;
    while (time(NULL) < t_end) {
        ipc_rxbuf_t msg;
        uint64_t t = 1000000000ull; /* wake up once a second to check t_end */
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, NULL, &t, NULL);
        rcvid_t rcvid = MsgReceive(chid, &msg, sizeof msg, NULL);
        if (rcvid == -1) continue;
        if (rcvid == 0) {
            if (msg.pulse.code == _PULSE_CODE_UNBLOCK) unblocks++; /* ignored on purpose */
            else if (msg.pulse.code == _PULSE_CODE_DISCONNECT) ConnectDetach(msg.pulse.scoid);
            continue;
        }
        if (msg.type == _IO_CONNECT) {
            if (hold_connect) {
                held++; /* never replied: the opener stays blocked */
                continue;
            }
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }
        if (msg.type == CANARY_MSG_CTRL_REQ && answered < answer_n) {
            canary_ctrl_rep_t rep;
            memset(&rep, 0, sizeof rep);
            rep.seq = ((const canary_ctrl_req_t *)(const void *)&msg)->seq;
            MsgReply(rcvid, EOK, &rep, sizeof rep);
            answered++;
            continue;
        }
        if (msg.type == CANARY_MSG_CTRL_REQ) {
            held++; /* the client stays REPLY-blocked */
            continue;
        }
        MsgError(rcvid, ENOSYS);
    }
    printf("hostile_ai: answered %d, held %d, ignored %d unblock pulses\n", answered, held, unblocks);
    name_detach(att, 0);
    return 0;
}
