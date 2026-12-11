/*
 * ham_ext.c - HAM-1 from outside: model_mgr attaches every ctrl_ai instance to
 * HAM by pid, with a restart action, so the instance itself never connects to
 * HAM (a root-opened /proc/ham connection inside an untrusted process could
 * register actions that HAM would execute as root; ISO-1).
 *
 *   ham_attach("canary_ai_<ver>", 0, pid, NULL, 0)   monitor the running instance
 *   CONDDEATH (HREARMAFTERRESTART)                    on death:
 *     ham_action_restart(line, HREARMAFTERRESTART)    run the instance's command
 *                                                     line again, through canary_exec
 *                                                     (uid, security type and limits
 *                                                     set before ctrl_ai runs)
 *     ham_action_log
 *
 * A hang is not detected here (no heartbeat): the supervisor counts blamed
 * timeouts and model_mgr kills the instance (main.c), which HAM sees as a death.
 *
 * HAM API (SDP 8.0 docs):
 *   ham_attach()          https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_attach.html
 *   ham_condition()       https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_condition.html
 *   ham_action_restart()  https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_action_restart.html
 *   ham_detach_name()     https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_detach_name.html
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include "ham_ext.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <ha/ham.h>

#include "log.h"

static int g_connected;

int ham_ext_attach(const char *ver, pid_t pid, const char *line)
{
    char ename[48];
    snprintf(ename, sizeof ename, "canary_ai_%s", ver);
    if (!g_connected) {
        if (ham_connect(0) == -1) {
            LOGW("model_mgr: HAM not reachable (%s): %s runs without restart on death", strerror(errno), ename);
            return -1;
        }
        g_connected = 1;
    }
    ham_entity_t *e = ham_attach(ename, 0, pid, NULL, 0);
    if (e == NULL && errno == EEXIST) {
        /* a previous instance of this version: replace its entity */
        ham_detach_name(0, ename, 0);
        e = ham_attach(ename, 0, pid, NULL, 0);
    }
    if (e == NULL) {
        LOGE("model_mgr: ham_attach(%s, pid %d): %s", ename, (int)pid, strerror(errno));
        return -1;
    }
    ham_condition_t *c = ham_condition(e, CONDDEATH, "death", HREARMAFTERRESTART);
    if (c == NULL || ham_action_restart(c, "restart", line, HREARMAFTERRESTART) == NULL) {
        LOGE("model_mgr: HAM restart action for %s: %s", ename, strerror(errno));
        ham_entity_handle_free(e);
        return -1;
    }
    ham_action_log(c, "log", "canary: ctrl_ai died, restarting", 0, 0, HREARMAFTERRESTART);
    ham_condition_handle_free(c);
    ham_entity_handle_free(e);
    LOGI("model_mgr: HAM watches %s (pid %d), restart: %s", ename, (int)pid, line);
    return 0;
}

void ham_ext_detach(const char *ver)
{
    char ename[48];
    snprintf(ename, sizeof ename, "canary_ai_%s", ver);
    if (ham_detach_name(0, ename, 0) == 0) LOGI("model_mgr: HAM no longer watches %s", ename);
}
