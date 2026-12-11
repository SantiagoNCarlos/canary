/*
 * ai_call.c - the supervisor's AI caller threads (SUP-2 / QNX-3).
 *
 * Why: a TimerTimeout() deadline on MsgSend() does not release the client
 * while the request has woken a RECEIVE-blocked server thread that cannot run
 * (docs/evidence/2026-12-02_tmo_root_cause.md). ctrl_ai runs at a fixed 20
 * (_NTO_CHF_FIXED_PRIORITY, QNX-3), so anything between 21 and 54 that holds
 * its CPUs could keep the 10 ms loop blocked far past D_ai. So the loop never
 * sends to an AI itself:
 *   - one caller thread per AI slot (SCHED_FIFO prio.supervisor_ai_call = 54)
 *     waits for a pulse on a private channel and does the MsgSend() to the AI,
 *     with its own TimerTimeout(D_ai);
 *   - the loop posts the request with a pulse and waits for the result on
 *     another private channel of its own, with TimerTimeout(RECEIVE) up to its
 *     deadline. Nothing outside the supervisor takes part in that wait, so
 *     the deadline holds; if it expires, the tick goes on with u_safe;
 *   - a caller still blocked on an earlier request makes the slot "busy": the
 *     loop does not send again and counts this tick as a timeout (V1) of that
 *     model, until the call returns or model_mgr kills the instance (HAM-1);
 *   - a result that arrives after the loop gave up is discarded (sequence).
 * One caller per slot, so a stuck model never delays another (after a
 * rollback the standby gets its own caller).
 * Pulses never block (MsgSendPulse), and both channels are private and
 * created with _NTO_CHF_FIXED_PRIORITY, so no thread's priority changes.
 *
 * QNX SDP 8.0:
 *   MsgSendPulse():    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/m/msgsendpulse.html
 *   MsgReceivePulse(): https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/m/msgreceivepulse.html
 *   TimerTimeout(_NTO_TIMEOUT_RECEIVE | TIMER_ABSTIME):
 *                      https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/timertimeout.html
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <string.h>
#include <time.h>
#include <sys/neutrino.h>

#include "canary_msg.h"
#include "ipc.h"
#include "log.h"
#include "params.h"
#include "rt.h"
#include "sup.h"

#define PULSE_CALL (_PULSE_CODE_MINAVAIL + 6)
#define PULSE_DONE (_PULSE_CODE_MINAVAIL + 7)
#define PULSE_STOP (_PULSE_CODE_MINAVAIL + 8)

typedef struct {
    _Atomic int busy;       /* 1 from the post until the caller's MsgSend returns */
    /* request: written by the loop while busy == 0, before the post */
    int coid;
    canary_ctrl_req_t req;
    uint64_t t_post;
    /* result: written by the caller, then published through res_seq */
    int err;
    uint64_t rtt_ns;
    canary_ctrl_rep_t rep;
    _Atomic uint32_t res_seq;
} ai_call_t;

static ai_call_t g_call[SUP_SLOTS];
static int g_call_chid = -1, g_call_coid = -1; /* loop -> callers */
static int g_res_chid = -1, g_res_coid = -1;   /* callers -> loop */
static pthread_t g_thr[SUP_SLOTS];
static sup_shared_t *g_sh;

static void *caller_thread(void *arg)
{
    (void)arg;
    int r = rt_set_runmask(g_sh->runmask);
    if (r != 0) LOGE("ai_call: runmask 0x%llx: %s", (unsigned long long)g_sh->runmask, strerror(r));
    for (;;) {
        struct _pulse p;
        if (MsgReceivePulse(g_call_chid, &p, sizeof p, NULL) == -1) continue;
        if (p.code == PULSE_STOP) break;
        if (p.code != PULSE_CALL) continue;
        int slot = p.value.sival_int;
        if (slot < 0 || slot >= SUP_SLOTS) continue;
        ai_call_t *c = &g_call[slot];
        canary_ctrl_rep_t rep;
        uint64_t t0 = rt_now_ns();
        long ret = ipc_send_deadline(c->coid, &c->req, sizeof c->req, &rep, sizeof rep, CANARY_TIMING_D_AI_NS);
        c->err = ret == -1 ? errno : 0;
        c->rtt_ns = rt_now_ns() - t0;
        if (ret != -1) c->rep = rep;
        atomic_store_explicit(&c->res_seq, c->req.seq, memory_order_release);
        atomic_store_explicit(&c->busy, 0, memory_order_release);
        MsgSendPulse(g_res_coid, CANARY_PRIO_SUPERVISOR, PULSE_DONE, slot);
    }
    return NULL;
}

int ai_call_start(sup_shared_t *sh)
{
    g_sh = sh;
    g_call_chid = ChannelCreate(_NTO_CHF_PRIVATE | _NTO_CHF_FIXED_PRIORITY);
    g_res_chid = ChannelCreate(_NTO_CHF_PRIVATE | _NTO_CHF_FIXED_PRIORITY);
    if (g_call_chid == -1 || g_res_chid == -1) return -1;
    g_call_coid = ConnectAttach(0, 0, g_call_chid, _NTO_SIDE_CHANNEL, 0);
    g_res_coid = ConnectAttach(0, 0, g_res_chid, _NTO_SIDE_CHANNEL, 0);
    if (g_call_coid == -1 || g_res_coid == -1) return -1;
    pthread_attr_t a;
    struct sched_param sp = {.sched_priority = CANARY_PRIO_SUPERVISOR_AI_CALL};
    pthread_attr_init(&a);
    pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&a, SCHED_FIFO);
    pthread_attr_setschedparam(&a, &sp);
    for (int i = 0; i < SUP_SLOTS; i++) {
        atomic_store(&g_call[i].busy, 0);
        atomic_store(&g_call[i].res_seq, 0);
        int r = pthread_create(&g_thr[i], &a, caller_thread, NULL);
        if (r != 0) {
            pthread_attr_destroy(&a);
            errno = r;
            return -1;
        }
        pthread_setname_np(g_thr[i], "ai_call");
    }
    pthread_attr_destroy(&a);
    return 0;
}

void ai_call_stop(void)
{
    /* a caller blocked in an AI request is not joined: it ends with the process */
    for (int i = 0; i < SUP_SLOTS; i++) MsgSendPulse(g_call_coid, CANARY_PRIO_SUPERVISOR_AI_CALL, PULSE_STOP, 0);
}

int ai_call(int slot, int coid, const canary_ctrl_req_t *req, uint64_t deadline_ns, double *u, uint64_t *rtt,
            canary_ctrl_rep_t *rep, int *busy, int *own_fault)
{
    *busy = 0;
    *own_fault = 0;
    *rtt = 0;
    if (coid == -1 || slot < 0 || slot >= SUP_SLOTS) return ENOTCONN;
    ai_call_t *c = &g_call[slot];
    const uint64_t t0 = rt_now_ns();
    if (atomic_load_explicit(&c->busy, memory_order_acquire)) {
        /* the previous request to this model has not returned: no new send */
        *busy = 1;
        *rtt = t0 - c->t_post;
        return ETIMEDOUT;
    }
    c->coid = coid;
    c->req = *req;
    c->t_post = t0;
    atomic_store_explicit(&c->busy, 1, memory_order_release);
    /* A failure of the supervisor's own channels (the post, arming the
     * deadline, a receive error other than the deadline) is not the model's:
     * *own_fault tells the loop to apply u_safe without blaming it. */
    if (MsgSendPulse(g_call_coid, CANARY_PRIO_SUPERVISOR_AI_CALL, PULSE_CALL, slot) == -1) {
        int e = errno;
        atomic_store(&c->busy, 0);
        *own_fault = 1;
        return e;
    }
    const uint64_t until = t0 + deadline_ns;
    for (;;) {
        uint64_t abs = until;
        if (TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE | TIMER_ABSTIME, NULL, &abs, NULL) == -1) {
            /* without a deadline the receive below could wait forever: give up
             * now; the caller's late result is discarded (sequence) */
            *own_fault = 1;
            *rtt = rt_now_ns() - t0;
            return ETIMEDOUT;
        }
        struct _pulse p;
        if (MsgReceivePulse(g_res_chid, &p, sizeof p, NULL) == -1) {
            int e = errno;
            if (e == EINTR) continue; /* the deadline is absolute */
            if (e != ETIMEDOUT) *own_fault = 1;
            *rtt = rt_now_ns() - t0;
            return e;
        }
        /* results of earlier requests (to this or another slot) are stale */
        if (p.code != PULSE_DONE || p.value.sival_int != slot) continue;
        if (atomic_load_explicit(&c->res_seq, memory_order_acquire) != req->seq) continue;
        *rtt = c->rtt_ns;
        if (c->err != 0) return c->err;
        *rep = c->rep;
        if (rep->seq != req->seq || rep->status != 0) return EBADMSG;
        *u = rep->u;
        return 0;
    }
}
