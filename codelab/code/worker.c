/*
 * worker.c - the untrusted process. It registers a name, waits for requests
 * and answers each one with a command. SIGUSR1 makes it hang: it takes the
 * next request and spins without replying. SIGUSR2 ends the hang; for
 * safety it also ends by itself after 10 s.
 *
 * Usage: worker [-f] [-u]
 *   -f      create the channel with _NTO_CHF_FIXED_PRIORITY
 *   -u      use the channel name_attach() creates by itself, which has
 *           _NTO_CHF_UNBLOCK (step 8 shows what that does to a deadline)
 *
 * QNX SDP 8.0 references:
 *   name_attach():   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/n/name_attach.html
 *   MsgReceive():    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/m/msgreceive.html
 *   MsgReply():      https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/m/msgreply.html
 *   ChannelCreate() flags: https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/channelcreate.html
 *   dispatch_create_channel(): https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/d/dispatch_create_channel.html
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <signal.h>
#include <sys/dispatch.h>
#include <unistd.h>

#include "common.h"

static volatile sig_atomic_t g_hang;
static void on_hang(int sig) { (void)sig; g_hang = 1; }
static void on_resume(int sig) { (void)sig; g_hang = 0; }

/*
 * Register WORKER_NAME. name_attach(NULL, ...) would create a channel with
 * _NTO_CHF_UNBLOCK, which lets a server hold a client past its deadline, so
 * we create the channel ourselves, with only the flags we want, and hand it
 * to name_attach() through a dispatch handle.
 */
static name_attach_t *attach(int fixed, int unblock)
{
    if (unblock) return name_attach(NULL, WORKER_NAME, 0);
    int chid = ChannelCreate(_NTO_CHF_DISCONNECT | (fixed ? _NTO_CHF_FIXED_PRIORITY : 0));
    if (chid == -1) return NULL;
    dispatch_t *dpp = dispatch_create_channel(chid, 0);
    if (dpp == NULL) return NULL;
    return name_attach(dpp, WORKER_NAME, 0);
}

typedef union {
    uint16_t type;
    struct _pulse pulse;
    request_t req;
} message_t;

int main(int argc, char **argv)
{
    int fixed = 0, unblock = 0, opt;
    while ((opt = getopt(argc, argv, "fu")) != -1) {
        if (opt == 'f') fixed = 1;
        else if (opt == 'u') unblock = 1;
        else return 2;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    pin_to_cpu(1);
    set_priority(10);
    signal(SIGUSR1, on_hang);
    signal(SIGUSR2, on_resume);

    name_attach_t *att = attach(fixed, unblock);
    if (att == NULL) {
        perror("name_attach");
        return 1;
    }
    printf("worker: pid %d, priority 10, CPU 1, channel %s\n", getpid(),
           unblock ? "from name_attach() (_NTO_CHF_UNBLOCK)"
           : fixed ? "with _NTO_CHF_FIXED_PRIORITY"
                   : "with priority inheritance (the default)");

    for (;;) {
        message_t msg;
        rcvid_t rcvid = MsgReceive(att->chid, &msg, sizeof msg, NULL);
        if (rcvid == -1) continue;
        if (rcvid == 0) { /* a pulse: a client went away */
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT) ConnectDetach(msg.pulse.scoid);
            continue;
        }
        if (msg.type == _IO_CONNECT) { /* a client called name_open() */
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }
        if (msg.type != MSG_REQUEST) {
            MsgError(rcvid, ENOSYS);
            continue;
        }
        if (g_hang) {
            printf("worker: hanging on request %u\n", (unsigned)msg.req.seq);
            const uint64_t give_up = now_ns() + 10000000000u;
            while (g_hang && now_ns() < give_up) {
                /* the bug: spin, holding the request, until SIGUSR2 (or 10 s, for safety) */
            }
            g_hang = 0;
            printf("worker: replying again\n");
        }
        reply_t rep = {.seq = msg.req.seq, .command = 0.0 - 0.5 * msg.req.sensor};
        MsgReply(rcvid, EOK, &rep, sizeof rep);
    }
}
