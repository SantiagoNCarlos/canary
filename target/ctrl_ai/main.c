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
 * HAM (HAM-1, ham_hb.c): the instance self-attaches to HAM as canary_ai_<ver>
 * and heartbeats from the same thread that serves requests (driven by a
 * periodic pulse on the service channel), so a model stuck inside a request
 * stops the heartbeat; HAM then kills and restarts it. If HAM is not running
 * the instance still serves, without liveness monitoring (-N skips HAM).
 *
 * Test fault until AI-5 lands: SIGUSR1 = hang inside the next request
 * (SIGUSR2 clears it). A crash is `kill -SEGV <pid>`.
 *
 * Usage: ctrl_ai -m <model.cnry> -n <ver> [-N] [-p prio] [-c runmask]
 *   -c: CPU affinity (default: platform profile; kept across HAM restarts)
 *   -u: unprivileged uid:gid to drop to (default: params.json iso; ISO-1)
 *   -p: start priority (default and maximum: prio.ctrl_ai). model_mgr starts a
 *       new instance at prio.ctrl_ai_load and raises it when the shadow starts.
 *
 * Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <grp.h>
#include <sys/neutrino.h>
#include <sys/resource.h>

#include "canary_msg.h"
#include "cnry.h"
#include "ham_hb.h"
#include "ipc.h"
#include "log.h"
#include "params.h"
#include "rt.h"

#define MAX_FILE (256 * 1024)
#define BEAT_PULSE (_PULSE_CODE_MINAVAIL + 2)

static uint8_t g_file[MAX_FILE];
static cnry_model_t g_model;
static volatile sig_atomic_t g_hang;

static void on_fault(int sig)
{
    g_hang = (sig == SIGUSR1);
}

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

/*
 * ISO-1. RLIMIT_AS caps the address space (a model cannot make the process
 * grow without bound):
 *   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/s/setrlimit.html
 * Privileges are dropped with setgroups() + setregid() + setreuid() (both ids
 * the same, as the setuid() page recommends), then checked: getting root back
 * must fail.
 *   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/s/setuid.html
 * The drop happens after name_attach() and the HAM self-attach (HAM refuses an
 * unprivileged process: EACCES, measured) and before the model file, the
 * untrusted input, is read. HAM restarts the instance as root with the same
 * command line, so a restarted instance goes through the same drop.
 */
static int limit_memory(unsigned mb)
{
    struct rlimit rl;
    rl.rlim_cur = rl.rlim_max = (rlim_t)mb * 1024u * 1024u;
    return setrlimit(RLIMIT_AS, &rl) == -1 ? errno : 0;
}

static int drop_privileges(uid_t uid, gid_t gid)
{
    if (geteuid() != 0) return 0; /* already unprivileged */
    if (setgroups(0, NULL) == -1) return errno;
    if (setregid(gid, gid) == -1) return errno;
    if (setreuid(uid, uid) == -1) return errno;
    if (setreuid(0, 0) != -1 || geteuid() == 0) return EPERM; /* must not be able to get root back */
    return 0;
}

int main(int argc, char **argv)
{
    const char *path = NULL, *ver = NULL;
    int opt, use_ham = 1, prio = CANARY_PRIO_CTRL_AI;
    uint64_t runmask = CANARY_PLATFORM_RUNMASK;
    unsigned uid = CANARY_ISO_AI_UID, gid = CANARY_ISO_AI_GID;
    while ((opt = getopt(argc, argv, "m:n:Np:c:u:")) != -1) {
        if (opt == 'm') path = optarg;
        else if (opt == 'u') {
            if (sscanf(optarg, "%u:%u", &uid, &gid) != 2 || uid == 0) {
                fprintf(stderr, "ctrl_ai: -u needs <uid>:<gid> with uid != 0\n");
                return 2;
            }
        }
        else if (opt == 'c') runmask = strtoull(optarg, NULL, 0);
        else if (opt == 'p') prio = atoi(optarg);
        else if (opt == 'n') ver = optarg;
        else if (opt == 'N') use_ham = 0;
    }
    if (path == NULL || ver == NULL || strlen(ver) > 16) {
        fprintf(stderr, "usage: ctrl_ai -m <model.cnry> -n <ver> [-N] [-p prio] [-c runmask] [-u uid:gid]\n");
        return 2;
    }
    log_init("ctrl_ai");
    int e = limit_memory(CANARY_ISO_AI_RLIMIT_AS_MB);
    if (e != 0) {
        fprintf(stderr, "ctrl_ai: RLIMIT_AS %u MB: %s\n", (unsigned)CANARY_ISO_AI_RLIMIT_AS_MB, strerror(e));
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
    if (prio < 1 || prio > CANARY_PRIO_CTRL_AI) prio = CANARY_PRIO_CTRL_AI; /* never above the AI priority */
    int r = rt_set_fifo(prio);
    if (r != 0) fprintf(stderr, "ctrl_ai: SCHED_FIFO %d: %s\n", prio, strerror(r));
    r = rt_set_runmask(runmask);
    if (r != 0) fprintf(stderr, "ctrl_ai: runmask 0x%llx: %s\n", (unsigned long long)runmask, strerror(r));
    else if (runmask) LOGI("ctrl_ai: %s runmask 0x%llx", ver, (unsigned long long)runmask);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_fault;
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);

    /* Heartbeat tick on the service channel itself (see the header). */
    timer_t beat_timer;
    int beat_coid = -1;
    if (use_ham) {
        char exe[PATH_MAX], model[PATH_MAX], line[3 * PATH_MAX];
        if (realpath(argv[0], exe) == NULL || realpath(path, model) == NULL) {
            fprintf(stderr, "ctrl_ai: realpath: %s\n", strerror(errno));
            return 1;
        }
        /* HAM spawns this full command line on a restart (ham_action_restart). */
        snprintf(line, sizeof line, "%s -m %s -n %s -c 0x%llx -u %u:%u", exe, model, ver, (unsigned long long)runmask,
                 uid, gid);
        int h = ham_hb_attach(ver, line, (uint64_t)CANARY_HAM_HB_PERIOD_MS * 1000000u, CANARY_HAM_MISS_LOW,
                              CANARY_HAM_MISS_HIGH);
        if (h < 0) {
            fprintf(stderr, "ctrl_ai: HAM not available (%s), running without liveness monitoring\n",
                    strerror(errno));
            LOGW("ctrl_ai: HAM not available: %s", strerror(errno));
        } else {
            fprintf(stderr, "ctrl_ai: attached to HAM as canary_ai_%s%s\n", ver, h == 1 ? " (restarted)" : "");
            if (rt_periodic_pulse_timer(chid, BEAT_PULSE, CANARY_PRIO_CTRL_AI,
                                        (uint64_t)CANARY_HAM_BEAT_EVERY_MS * 1000000u, &beat_timer, &beat_coid) != 0) {
                fprintf(stderr, "ctrl_ai: heartbeat timer: %s\n", strerror(errno));
                return 1;
            }
            ham_hb_beat();
        }
    }

    /* ISO-1: from here on the process is unprivileged; only then is the
     * untrusted model file read and parsed */
    e = drop_privileges((uid_t)uid, (gid_t)gid);
    if (e != 0) {
        fprintf(stderr, "ctrl_ai: cannot drop privileges to %u:%u: %s\n", uid, gid, strerror(e));
        LOGE("ctrl_ai: %s: cannot drop privileges to %u:%u: %s (refusing to serve as root)", ver, uid, gid, strerror(e));
        ham_hb_detach(); /* a clean exit: HAM must not restart us in a loop */
        return 1;
    }
    if (load_model(path) != 0) {
        ham_hb_detach();
        return 1;
    }
    LOGI("ctrl_ai: %s running as uid %d gid %d, RLIMIT_AS %u MB", ver, (int)getuid(), (int)getgid(),
         (unsigned)CANARY_ISO_AI_RLIMIT_AS_MB);
    LOGI("ctrl_ai: %s serving %s (%u layers, crc %08x)", ver, name, (unsigned)g_model.n_layers, (unsigned)g_model.crc);
    fprintf(stderr, "ctrl_ai: model %s (crc %08x) serving %s at prio %d as uid %d, RLIMIT_AS %u MB\n", path,
            (unsigned)g_model.crc, name, prio, (int)getuid(), (unsigned)CANARY_ISO_AI_RLIMIT_AS_MB);

    ipc_rxbuf_t msg;
    uint64_t served = 0, twin = 0;
    /* diagnostics: the serving thread also sends the HAM heartbeat (a blocking
     * call); log its worst duration and the worst request service time every 10 s */
    uint64_t beat_max = 0, beat_over1ms = 0, beats = 0, req_max = 0, stat_t = rt_now_ns();
    uint32_t prev_service_us = 0;
    int32_t prev_reply_err = 0;
    while (!*stop) {
        rcvid_t rcvid = MsgReceive(chid, &msg, sizeof msg, NULL);
        const uint64_t t_recv = rt_now_ns();
        if (rcvid == -1) continue;
        if (ipc_handle_system(rcvid, &msg)) continue;
        if (rcvid == 0) {
            if (msg.pulse.code == BEAT_PULSE) {
                uint64_t t0 = rt_now_ns();
                ham_hb_beat();
                uint64_t d = rt_now_ns() - t0;
                beats++;
                if (d > beat_max) beat_max = d;
                if (d > 1000000u) beat_over1ms++;
            }
            if (rt_now_ns() - stat_t > 10000000000ull) {
                LOGI("ctrl_ai: %s last 10 s: heartbeat worst %llu us (%llu of %llu over 1 ms), request worst %llu us, "
                     "%llu requests (%llu twin)", ver, (unsigned long long)(beat_max / 1000),
                     (unsigned long long)beat_over1ms, (unsigned long long)beats, (unsigned long long)(req_max / 1000),
                     (unsigned long long)served, (unsigned long long)twin);
                beat_max = beat_over1ms = beats = req_max = 0;
                stat_t = rt_now_ns();
            }
            continue;
        }
        if (msg.type != CANARY_MSG_CTRL_REQ) {
            MsgError(rcvid, ENOSYS);
            continue;
        }
        const canary_ctrl_req_t *req = (const canary_ctrl_req_t *)&msg;
        if (g_hang) {
            /* Deliberate hang: no reply, and no heartbeat either. */
            LOGW("ctrl_ai: %s hanging on request %u", ver, (unsigned)req->seq);
            while (g_hang && !*stop) {
            }
        }
        canary_ctrl_rep_t rep = {0, req->seq, cnry_eval(&g_model, req->x), 0, prev_service_us, prev_reply_err, 0};
        uint64_t dq = rt_now_ns() - t_recv;
        rep.service_us = (uint32_t)(dq / 1000u);
        prev_reply_err = MsgReply(rcvid, EOK, &rep, sizeof rep) == -1 ? errno : 0;
        prev_service_us = rep.service_us;
        if (dq > req_max) req_max = dq;
        served++;
        if (req->flags & CANARY_CTRL_F_TWIN) twin++;
    }
    ham_hb_detach(); /* clean stop: HAM must not restart us */
    name_detach(att, 0);
    LOGI("ctrl_ai: %s stopped after %llu requests (%llu twin)", ver, (unsigned long long)served,
         (unsigned long long)twin);
    return 0;
}
