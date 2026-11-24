/*
 * ham_hb.c - HAM liveness for a ctrl_ai instance (HAM-1).
 *
 * The instance attaches itself to HAM as a self-attached entity named
 * canary_ai_<ver> and commits to a heartbeat. Conditions and actions:
 *
 *   CONDDEATH            restart the instance with its own command line
 *                        (ham_action_restart, re-armed after each restart)
 *                        and log it
 *   CONDHBEATMISSEDHIGH  the instance is alive but stuck (e.g. a hung model):
 *                        HAM sends it SIGKILL (ham_action_notify_signal),
 *                        which in turn raises CONDDEATH -> restart
 *
 * The supervisor does not wait for any of this: it already switched to
 * ctrl_safe in the same tick (SUP-2). HAM brings the instance back so the
 * model can be evaluated again (SUP-8).
 *
 * HAM docs (QNX SDP 8.0):
 *   ham_attach_self()  https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_attach_self.html
 *   ham_condition()    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_condition.html
 *   ham_action_restart() https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_action_restart.html
 *   ham_action_notify_signal() https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_action_notify_signal.html
 *   ham_heartbeat()    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_heartbeat.html
 *
 * Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <ha/ham.h>

#include "ham_hb.h"
#include "log.h"

static ham_entity_t *g_ehdl;

static ham_condition_t *add_cond(int type, const char *cname)
{
    /* HREARMAFTERRESTART: keep the condition across restarts (death
     * conditions are pruned by default). */
    ham_condition_t *c = ham_condition(g_ehdl, type, cname, HREARMAFTERRESTART);
    if (c == NULL) LOGE("ctrl_ai: ham_condition(%s): %s", cname, strerror(errno));
    return c;
}

int ham_hb_attach(const char *ver, const char *restart_line, uint64_t hb_ns, int miss_low, int miss_high)
{
    char ename[48];
    snprintf(ename, sizeof ename, "canary_ai_%s", ver);

    /* ham_attach_self() opens its own connection; ham_condition() needs the
     * explicit ham_connect() (see the ham_condition() note). */
    int restarted = 0;
    g_ehdl = ham_attach_self(ename, hb_ns, miss_low, miss_high, 0);
    if (g_ehdl == NULL && errno == EEXIST) {
        /* We were restarted by HAM: the old entity is still there, bound to
         * the dead pid. Heartbeats only count for the process that
         * self-attached, so drop it and attach this process afresh. */
        restarted = 1;
        if (ham_detach_name(0, ename, 0) == -1)
            LOGW("ctrl_ai: ham_detach_name(%s): %s", ename, strerror(errno));
        g_ehdl = ham_attach_self(ename, hb_ns, miss_low, miss_high, 0);
    }
    if (g_ehdl == NULL) {
        return -1;
    }
    if (ham_connect(0) == -1) {
        LOGE("ctrl_ai: ham_connect: %s", strerror(errno));
        return -1;
    }
    ham_condition_t *death = add_cond(CONDDEATH, "death");
    if (death != NULL) {
        if (ham_action_restart(death, "restart", restart_line, HREARMAFTERRESTART) == NULL)
            LOGE("ctrl_ai: ham_action_restart: %s", strerror(errno));
        ham_action_log(death, "log", "canary: ctrl_ai died, restarting", 0, 0, HREARMAFTERRESTART);
    }
    ham_condition_t *hb = add_cond(CONDHBEATMISSEDHIGH, "hbmiss");
    if (hb != NULL) {
        /* Bound to this pid; a restarted instance re-creates the entity
         * (EEXIST path above), so the action always targets the live pid. */
        if (ham_action_notify_signal(hb, "kill", 0, getpid(), SIGKILL, 0, 0, HREARMAFTERRESTART) == NULL)
            LOGE("ctrl_ai: ham_action_notify_signal: %s", strerror(errno));
        ham_action_log(hb, "log", "canary: ctrl_ai missed heartbeats, killing it", 0, 0, HREARMAFTERRESTART);
    }
    LOGI("ctrl_ai: attached to HAM as %s (hb %llu ms, low %d, high %d)%s", ename,
         (unsigned long long)(hb_ns / 1000000u), miss_low, miss_high, restarted ? " after a restart" : "");
    return restarted;
}

void ham_hb_beat(void)
{
    if (g_ehdl != NULL) ham_heartbeat();
}

void ham_hb_detach(void)
{
    if (g_ehdl != NULL) {
        ham_detach_self(g_ehdl, 0);
        g_ehdl = NULL;
    }
}
