/*
 * ham_notify.c - HAM-2: HAM tells the supervisor by pulse when an AI instance
 * dies or misses its heartbeat.
 *
 * model_mgr attaches every ctrl_ai to HAM as entity canary_ai_<ver> (HAM-1,
 * target/model_mgr/ham_ext.c). For each connected slot, the eval thread adds a
 * condition of its own to that entity, named after the supervisor's pid so it
 * never clashes with model_mgr's restart condition or with a previous
 * supervisor's:
 *
 *   sup<pid>_death   CONDDEATH            -> pulse EVAL_PULSE_HAM, value slot | 1 << 8
 *
 * (The entity is attached by model_mgr by pid; it has no heartbeat, so there
 * is no missed-heartbeat condition: a hang is the supervisor's HANG event.)
 *
 * The pulse goes to the eval thread's channel. It is informational: the 10 ms
 * loop already switched to ctrl_safe in the tick the instance stopped
 * answering. It feeds the events ring (and the black box, BB-1), and lets the
 * eval thread reject a shadow at once. The eval thread re-arms it after every
 * reconnect (harmless if the entity kept the condition across the restart).
 *
 * The supervisor itself (ham_watch_self): it attaches its own pid to HAM as
 * entity canary_supervisor, with a death condition whose action restarts it
 * as "supervisor -R" (no model active: ctrl_safe commands; models earn their
 * place again through shadow and probation). HAM detects a death by a signal
 * (SIGKILL, SIGSEGV...); a clean exit (SIGTERM from canary_stop.sh) detaches
 * first, so it is not restarted.
 *
 * HAM API (SDP 8.0 docs):
 *   ham_attach()           https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_attach.html
 *   ham_action_restart()   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_action_restart.html
 *   ham_detach_name()      https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_detach_name.html
 *   ham_connect()          https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_connect.html
 *   ham_entity_handle()    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_entity_handle.html
 *   ham_condition()        https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_condition.html
 *   ham_action_notify_pulse() (topid, chid, pulsecode, value; HREARMAFTERRESTART)
 *                          https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_action_notify_pulse.html
 *   ham_condition_remove() https://www.qnx.com/developers/docs/8.0/com.qnx.doc.ham/topic/hamapi/ham_condition_remove.html
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include "ham_notify.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <ha/ham.h>

#include "log.h"
#include "sup.h"

static int g_connected;
static ham_entity_t *g_ent[SUP_SLOTS];
static ham_condition_t *g_cond[SUP_SLOTS][2];

void ham_notify_init(void)
{
    g_connected = ham_connect(0) == 0;
    if (!g_connected) LOGW("supervisor: HAM not reachable (%s): no HAM notifications", strerror(errno));
}

void ham_notify_detach(int slot)
{
    for (int k = 0; k < 2; k++) {
        if (g_cond[slot][k]) {
            ham_condition_remove(g_cond[slot][k], 0);
            ham_condition_handle_free(g_cond[slot][k]);
            g_cond[slot][k] = NULL;
        }
    }
    if (g_ent[slot]) {
        ham_entity_handle_free(g_ent[slot]);
        g_ent[slot] = NULL;
    }
}

int ham_notify_attach(int slot, const char *ver, int chid, int code)
{
    if (!g_connected) {
        g_connected = ham_connect(0) == 0;
        if (!g_connected) return -1;
    }
    ham_notify_detach(slot);
    char ename[48], cname[32];
    snprintf(ename, sizeof ename, "canary_ai_%s", ver);
    g_ent[slot] = ham_entity_handle(0, ename, 0);
    if (g_ent[slot] == NULL) return -1; /* not attached (yet): retried later */

    /* death only: the instances have no heartbeat any more (a hang is detected
     * by the supervisor itself, HANG event; HAM-1) and HAM rejects a
     * missed-heartbeat condition on such an entity (EINVAL, measured) */
    static const int types[1] = {CONDDEATH};
    static const char *suffix[1] = {"death"};
    for (int k = 0; k < 1; k++) {
        snprintf(cname, sizeof cname, "sup%d_%s", (int)getpid(), suffix[k]);
        g_cond[slot][k] = ham_condition(g_ent[slot], types[k], cname, HREARMAFTERRESTART);
        if (g_cond[slot][k] == NULL ||
            ham_action_notify_pulse(g_cond[slot][k], "pulse", 0, getpid(), chid, code, slot | ((k + 1) << 8),
                                    HREARMAFTERRESTART) == NULL) {
            LOGW("supervisor: HAM notification for %s (%s): %s", ename, cname, strerror(errno));
            ham_notify_detach(slot);
            return -1;
        }
    }
    LOGI("supervisor: HAM will notify the death of %s (HAM-2)", ename);
    return 0;
}

void ham_notify_fini(void)
{
    for (int i = 0; i < SUP_SLOTS; i++) ham_notify_detach(i);
    if (g_connected) ham_disconnect(0);
    g_connected = 0;
}

#define SUP_ENTITY "canary_supervisor"

int ham_watch_self(const char *line, int restarted)
{
    if (ham_connect(0) == -1) {
        LOGW("supervisor: HAM not reachable (%s): nothing restarts this supervisor if it dies", strerror(errno));
        return -1;
    }
    int rc = -1;
    ham_entity_t *e = ham_attach(SUP_ENTITY, 0, getpid(), NULL, 0);
    if (e == NULL && errno == EEXIST) {
        if (restarted) {
            /* HAM restarted us: its entity already follows this pid, and the
             * condition and the restart action were re-armed (HREARMAFTERRESTART) */
            LOGI("supervisor: HAM still watches %s (restarted by it, pid %d)", SUP_ENTITY, (int)getpid());
            ham_disconnect(0);
            return 0;
        }
        /* left over from a previous run: replace it */
        ham_detach_name(0, SUP_ENTITY, 0);
        e = ham_attach(SUP_ENTITY, 0, getpid(), NULL, 0);
    }
    if (e == NULL) {
        LOGE("supervisor: ham_attach(%s): %s", SUP_ENTITY, strerror(errno));
        ham_disconnect(0);
        return -1;
    }
    ham_condition_t *c = ham_condition(e, CONDDEATH, "death", HREARMAFTERRESTART);
    if (c != NULL && ham_action_restart(c, "restart", line, HREARMAFTERRESTART) != NULL) {
        ham_action_log(c, "log", "canary: supervisor died, restarting it with ctrl_safe in command", 0, 0,
                       HREARMAFTERRESTART);
        LOGI("supervisor: HAM watches %s (pid %d), restart: %s", SUP_ENTITY, (int)getpid(), line);
        rc = 0;
    } else {
        LOGE("supervisor: HAM restart action for %s: %s", SUP_ENTITY, strerror(errno));
        ham_detach_name(0, SUP_ENTITY, 0);
    }
    if (c) ham_condition_handle_free(c);
    ham_entity_handle_free(e);
    ham_disconnect(0);
    return rc;
}

void ham_unwatch_self(void)
{
    if (ham_detach_name(0, SUP_ENTITY, 0) == 0) LOGI("supervisor: clean exit, HAM no longer watches %s", SUP_ENTITY);
}
