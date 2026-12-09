/*
 * canary_isoprobe - ISO-2 check: can an unprivileged process (the AI's uid)
 * talk to Canary's trusted servers?
 *
 * As root it first resolves every trusted server's pid and channel
 * (name_open + ConnectServerInfo), then drops to iso.uid:iso.gid
 * (params.json) and, for each server, tries:
 *   1. name_open(name) + MsgSend - the normal path
 *   2. ConnectAttach(0, pid, chid) + MsgSend - the bypass that skips name_open
 * Neither connection needs the server's consent: name_open() lists no EPERM
 * error, and on 8.0 the server receives nothing until the first message
 * (observed: actuator_drv's refusal count includes only the messages). So the
 * line of defence is the message: each attempt prints DENIED (the message was
 * answered with EPERM) or NOT DENIED (it was accepted, or failed for another
 * reason, which proves nothing). Exit 0 only if every attempt was DENIED.
 *
 * Usage (root, Canary running): canary_isoprobe
 *
 * name_open():         https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/n/name_open.html
 * ConnectServerInfo(): https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/connectserverinfo.html
 * ConnectAttach():     https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/connectattach.html
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <grp.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "canary_msg.h"
#include "params.h"

typedef struct {
    const char *name;
    pid_t pid;
    int chid;
} target_t;

/* a message the server would act on if it accepted it (a full-force actuator
 * command for the actuator; a control request for the others) */
static long probe_send(int coid, const char *name)
{
    if (strcmp(name, CANARY_NAME_ACTUATOR) == 0) {
        canary_act_cmd_t c = {.type = CANARY_MSG_ACT_CMD, .mode = CANARY_MODE_AI, .seq = 0, .u = CANARY_PLANT_U_MAX};
        canary_act_rep_t r;
        return MsgSend(coid, &c, sizeof c, &r, sizeof r);
    }
    canary_ctrl_req_t q = {.type = CANARY_MSG_CTRL_REQ};
    canary_ctrl_rep_t r;
    return MsgSend(coid, &q, sizeof q, &r, sizeof r);
}

int main(void)
{
    target_t t[] = {{CANARY_NAME_ACTUATOR, -1, -1},
                    {CANARY_NAME_PLANT, -1, -1},
                    {CANARY_NAME_CTRL_SAFE, -1, -1},
                    {CANARY_NAME_SUPERVISOR, -1, -1}};
    const int n = (int)(sizeof t / sizeof t[0]);
    for (int i = 0; i < n; i++) {
        int coid = name_open(t[i].name, 0);
        struct _server_info si;
        if (coid != -1 && ConnectServerInfo(0, coid, &si) == coid) {
            t[i].pid = si.pid;
            t[i].chid = si.chid;
        }
        if (coid != -1) name_close(coid);
        if (t[i].pid == -1) printf("%-18s not running (skipped)\n", t[i].name);
    }
    if (setgroups(0, NULL) == -1 || setregid(CANARY_ISO_AI_GID, CANARY_ISO_AI_GID) == -1 ||
        setreuid(CANARY_ISO_AI_UID, CANARY_ISO_AI_UID) == -1) {
        perror("canary_isoprobe: drop");
        return 2;
    }
    printf("now uid %d gid %d (the AI's)\n", (int)getuid(), (int)getgid());
    int allowed = 0;
    for (int i = 0; i < n; i++) {
        if (t[i].pid == -1) continue;
        int coid = name_open(t[i].name, 0);
        if (coid == -1) {
            int e = errno;
            printf("%-18s name_open: %s (%s)\n", t[i].name, e == EPERM ? "DENIED" : "NOT DENIED", strerror(e));
            if (e != EPERM) allowed++;
        } else {
            long r = probe_send(coid, t[i].name);
            int e = r == -1 ? errno : 0;
            printf("%-18s name_open (connected) + MsgSend: %s (%s)\n", t[i].name, e == EPERM ? "DENIED" : "NOT DENIED",
                   r == -1 ? strerror(e) : "accepted");
            if (e != EPERM) allowed++;
            name_close(coid);
        }
        coid = ConnectAttach(0, t[i].pid, t[i].chid, _NTO_SIDE_CHANNEL, 0);
        if (coid == -1) {
            printf("%-18s ConnectAttach(pid %d, chid %d): DENIED (%s)\n", t[i].name, (int)t[i].pid, t[i].chid,
                   strerror(errno));
            continue;
        }
        long r = probe_send(coid, t[i].name);
        int e = r == -1 ? errno : 0;
        printf("%-18s ConnectAttach + MsgSend: %s (%s)\n", t[i].name, e == EPERM ? "DENIED" : "NOT DENIED",
               r == -1 ? strerror(e) : "accepted");
        if (e != EPERM) allowed++;
        ConnectDetach(coid);
    }
    printf("canary_isoprobe: %s\n", allowed ? "NOT every attempt was denied" : "every attempt DENIED (EPERM)");
    return allowed ? 1 : 0;
}
