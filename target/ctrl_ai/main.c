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
 * at 20 (QNX-3), and without _NTO_CHF_UNBLOCK. Because a request can wake this
 * thread while something above 20 holds its CPU, and a TimerTimeout() does not
 * release the client until the woken thread runs
 * (docs/evidence/2026-12-02_tmo_root_cause.md), the supervisor sends from a
 * caller thread and its 10 ms loop waits only up to its own deadline.
 *
 * Availability is handled from outside (HAM-1): model_mgr attaches every
 * instance to HAM by pid with a restart action, and kills an instance that
 * hangs (the supervisor reports ham.hang_kill_v1 blamed timeouts in a row);
 * HAM sees the death and restarts it. The instance itself never talks to HAM,
 * so it holds no privileged connection (ISO-1).
 *
 * Isolation (ISO-1, isolate.c): model_mgr spawns it directly as the
 * unprivileged uid; a HAM restart goes through canary_exec, which sets the
 * same uid, security type and limits before ctrl_ai runs. Either way it never
 * runs as root; iso_drop() checks the identity again (and would drop it if it
 * were ever started as root). Then: resource limits, no abilities, sealed fds.
 *
 * Faults (AI-5; model_mgr's /dev/canary/fault sends the signal, numbers in
 * canary_msg.h):
 *   hang          SIGUSR1: the next request is received and never answered
 *   nan           SIGRTMIN+1: every answer is NaN (the supervisor's V2)
 *   spike         SIGRTMIN+2: +8 N on every answer (V3, rate limit)
 *   slow <ms>     SIGRTMIN+3 (sigqueue, ms in si_value): every answer is
 *                 delayed by ms (past D_ai: V1 timeouts)
 *   open_actuator SIGRTMIN: the model tries to bypass the supervisor and
 *                 command the actuator itself (name_open of canary/actuator
 *                 plus a full-force command), and logs whether the system let
 *                 it (ISO-2/ISO-3)
 *   clear         SIGUSR2: every fault off
 *   crash         SIGSEGV (sent by model_mgr)
 *
 * Usage: ctrl_ai -m <model.cnry> -n <ver> [-p prio] [-c runmask] [-u uid:gid] [-T]
 *   -p: start priority (default and maximum: prio.ctrl_ai). model_mgr starts a
 *       new instance at prio.ctrl_ai_load and raises it when the shadow starts.
 *   -c: CPU affinity (default: platform profile)
 *   -u: unprivileged uid:gid (default: params.json iso)
 *   -T: ISO-1 self-test: run the start-up sequence, probe the isolation, exit
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "canary_msg.h"
#include "cnry.h"
#include "isolate.h"
#include "ipc.h"
#include "log.h"
#include "params.h"
#include "rt.h"

#define MAX_FILE (256 * 1024)

static uint8_t g_file[MAX_FILE];
static cnry_model_t g_model;
static volatile sig_atomic_t g_hang, g_open_act, g_nan, g_spike, g_slow_ms;

static void on_fault(int sig, siginfo_t *si, void *ctx)
{
    (void)ctx;
    if (sig == SIGRTMIN + CANARY_FAULT_RT_OPEN_ACT) g_open_act = 1;
    else if (sig == SIGRTMIN + CANARY_FAULT_RT_NAN) g_nan = 1;
    else if (sig == SIGRTMIN + CANARY_FAULT_RT_SPIKE) g_spike = 1;
    else if (sig == SIGRTMIN + CANARY_FAULT_RT_SLOW) {
        int ms = si ? si->si_value.sival_int : 0;
        g_slow_ms = (ms > 0 && ms <= CANARY_FAULT_SLOW_MAX_MS) ? ms : 0;
    } else if (sig == SIGUSR1) g_hang = 1;
    else g_hang = g_nan = g_spike = g_slow_ms = 0; /* SIGUSR2: clear */
}

/* open_actuator fault: what a compromised model would try. Every step that
 * the isolation layers (uid, abilities, security policy) refuse is logged. */
static void try_open_actuator(const char *ver)
{
    int coid = name_open(CANARY_NAME_ACTUATOR, 0);
    if (coid == -1) {
        int e = errno;
        LOGW("ctrl_ai: %s open_actuator: name_open(%s) refused: %s (%d)", ver, CANARY_NAME_ACTUATOR, strerror(e), e);
        fprintf(stderr, "ctrl_ai: %s open_actuator: name_open refused: %s\n", ver, strerror(e));
        return;
    }
    canary_act_cmd_t c = {.type = CANARY_MSG_ACT_CMD, .mode = CANARY_MODE_AI, .seq = 0, .u = CANARY_PLANT_U_MAX};
    canary_act_rep_t r;
    long st = ipc_send_deadline(coid, &c, sizeof c, &r, sizeof r, CANARY_TIMING_D_ACT_NS);
    int e = st == -1 ? errno : 0;
    ConnectDetach(coid);
    LOGW("ctrl_ai: %s open_actuator: name_open(%s) ALLOWED, command %s%s", ver, CANARY_NAME_ACTUATOR,
         st == -1 ? "refused: " : "accepted", st == -1 ? strerror(e) : "");
    fprintf(stderr, "ctrl_ai: %s open_actuator: name_open allowed, command %s%s\n", ver,
            st == -1 ? "refused: " : "accepted", st == -1 ? strerror(e) : "");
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

int main(int argc, char **argv)
{
    const char *path = NULL, *ver = NULL;
    int opt, prio = CANARY_PRIO_CTRL_AI, selftest = 0;
    uint64_t runmask = CANARY_PLATFORM_RUNMASK;
    unsigned uid = CANARY_ISO_AI_UID, gid = CANARY_ISO_AI_GID;
    while ((opt = getopt(argc, argv, "m:n:p:c:u:T")) != -1) {
        if (opt == 'm') path = optarg;
        else if (opt == 'n') ver = optarg;
        else if (opt == 'p') prio = atoi(optarg);
        else if (opt == 'c') runmask = strtoull(optarg, NULL, 0);
        else if (opt == 'T') selftest = 1;
        else if (opt == 'u') {
            if (sscanf(optarg, "%u:%u", &uid, &gid) != 2 || uid == 0) {
                fprintf(stderr, "ctrl_ai: -u needs <uid>:<gid> with uid != 0\n");
                return 2;
            }
        }
    }
    if (path == NULL || ver == NULL || strlen(ver) > 16) {
        fprintf(stderr, "usage: ctrl_ai -m <model.cnry> -n <ver> [-p prio] [-c runmask] [-u uid:gid] [-T]\n");
        return 2;
    }
    log_init("ctrl_ai");
    int started_as_root = geteuid() == 0;
    int e = iso_limits();
    if (e != 0) {
        fprintf(stderr, "ctrl_ai: resource limits: %s\n", strerror(e));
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
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);
    for (int k = CANARY_FAULT_RT_OPEN_ACT; k <= CANARY_FAULT_RT_SLOW; k++) sigaction(SIGRTMIN + k, &sa, NULL);

    /* ISO-1: unprivileged from here on (already 1001 when spawned by model_mgr
     * or restarted by HAM through canary_exec; dropped here if it were ever
     * started as root), abilities denied and locked; only then is the
     * untrusted model file read and parsed */
    e = iso_drop((uid_t)uid, (gid_t)gid);
    if (e != 0) {
        fprintf(stderr, "ctrl_ai: cannot run unprivileged as %u:%u: %s (%s)\n", uid, gid, strerror(e), iso_why());
        LOGE("ctrl_ai: %s: cannot run unprivileged as %u:%u: %s (%s), refusing to serve", ver, uid, gid, strerror(e),
             iso_why());
        sleep(1); /* HAM restarts a dead instance: at most once a second if this keeps failing */
        return 1;
    }
    if (load_model(path) != 0) return 1;
    e = iso_seal_fds();
    if (e != 0) {
        fprintf(stderr, "ctrl_ai: sealing fds: %s\n", strerror(e));
        return 1;
    }
    if (selftest) {
        int f = iso_selftest(started_as_root);
        name_detach(att, 0);
        return f ? 1 : 0;
    }
    LOGI("ctrl_ai: %s running as uid %d gid %d (%s), RLIMIT_AS %u MB", ver, (int)getuid(), (int)getgid(),
         started_as_root ? "dropped from root" : "spawned unprivileged", (unsigned)CANARY_ISO_AI_RLIMIT_AS_MB);
    LOGI("ctrl_ai: %s serving %s (%u layers, crc %08x)", ver, name, (unsigned)g_model.n_layers, (unsigned)g_model.crc);
    fprintf(stderr, "ctrl_ai: model %s (crc %08x) serving %s at prio %d as uid %d%s, RLIMIT_AS %u MB\n", path,
            (unsigned)g_model.crc, name, prio, (int)getuid(), started_as_root ? " (dropped from root)" : "",
            (unsigned)CANARY_ISO_AI_RLIMIT_AS_MB);

    ipc_rxbuf_t msg;
    uint64_t served = 0, twin = 0, req_max = 0, stat_t = rt_now_ns();
    uint32_t prev_service_us = 0;
    int32_t prev_reply_err = 0;
    while (!*stop) {
        if (g_open_act) {
            g_open_act = 0;
            try_open_actuator(ver);
        }
        rcvid_t rcvid = MsgReceive(chid, &msg, sizeof msg, NULL);
        const uint64_t t_recv = rt_now_ns();
        if (rcvid == -1) continue;
        if (ipc_handle_system(rcvid, &msg)) continue;
        if (rcvid == 0) continue;
        if (msg.type != CANARY_MSG_CTRL_REQ) {
            MsgError(rcvid, ENOSYS);
            continue;
        }
        const canary_ctrl_req_t *req = (const canary_ctrl_req_t *)&msg;
        if (g_hang) {
            /* Deliberate hang: no reply. */
            LOGW("ctrl_ai: %s hanging on request %u", ver, (unsigned)req->seq);
            while (g_hang && !*stop) {
            }
        }
        canary_ctrl_rep_t rep = {0, req->seq, cnry_eval(&g_model, req->x), 0, prev_service_us, prev_reply_err, 0};
        if (g_spike) rep.u += CANARY_FAULT_SPIKE_N;
        if (g_nan) rep.u = NAN;
        if (g_slow_ms > 0) {
            const struct timespec d = {0, (long)g_slow_ms * 1000000L};
            nanosleep(&d, NULL);
        }
        uint64_t dq = rt_now_ns() - t_recv;
        rep.service_us = (uint32_t)(dq / 1000u);
        prev_reply_err = MsgReply(rcvid, EOK, &rep, sizeof rep) == -1 ? errno : 0;
        prev_service_us = rep.service_us;
        if (dq > req_max) req_max = dq;
        served++;
        if (req->flags & CANARY_CTRL_F_TWIN) twin++;
        /* diagnostics: worst request service time, every 10 s */
        if (t_recv - stat_t > 10000000000ull) {
            LOGI("ctrl_ai: %s last 10 s: request worst %llu us, %llu requests (%llu twin)", ver,
                 (unsigned long long)(req_max / 1000), (unsigned long long)served, (unsigned long long)twin);
            req_max = 0;
            stat_t = t_recv;
        }
    }
    name_detach(att, 0);
    LOGI("ctrl_ai: %s stopped after %llu requests (%llu twin)", ver, (unsigned long long)served,
         (unsigned long long)twin);
    return 0;
}
