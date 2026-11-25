/*
 * model_mgr - the /dev/canary resource manager (MM-1) and model deployment
 * (MM-2). Prio 30, single-threaded; never on the control path.
 *
 *   /dev/canary/status    r   modes, models, shadow score, counters, events
 *                             (the same text as canary_stat, target/lib/status.c)
 *   /dev/canary/deploy    w   path to a .cnry: validate it, spawn ctrl_ai for
 *                             it (unless canary/ai/<ver> already runs), warm it
 *                             up (5 on-time replies in a row) and put it in
 *                             shadow (CMD_SET_SHADOW to the supervisor)
 *   /dev/canary/rollback  w   "1": manual rollback of the active model
 *   /dev/canary/kick      w   "<newtons> [ms]": force impulse on the plant
 *   /dev/canary/fault     w   "<ver> hang|clear|crash": fault injection into a
 *                             running ctrl_ai (nan, spike, slow, open_actuator
 *                             arrive with AI-5)
 *   /dev/canary/config    r   current deadlines and thresholds (writes: later)
 *
 * The version is the file name without ".cnry" (v4.cnry -> v4). A write
 * returns the number of bytes on success, otherwise fails with an errno the
 * shell prints: EINVAL (bad model or argument), ENOENT (no such file or
 * instance), EBUSY (a shadow request is pending), ETIMEDOUT (the instance did
 * not register its name in time), ENOTSUP.
 *
 * QNX calls (SDP 8.0 docs):
 *   resource manager skeleton: dispatch_create(), iofunc_func_init(),
 *   iofunc_attr_init(), resmgr_attach() per path, dispatch_block()/_handler()
 *     https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.resmgr/topic/skeleton_SIMPLE_ST_EG.html
 *     https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/r/resmgr_attach.html
 *   io_read / io_write handlers with iofunc_read_verify(), iofunc_write_verify(),
 *   _IO_SET_READ_NBYTES / _IO_SET_WRITE_NBYTES and resmgr_msgget()
 *     https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.resmgr/topic/read_write_Sample_IO_READ.html
 *     https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.resmgr/topic/read_write_Sample_IO_WRITE.html
 *   posix_spawn() with POSIX_SPAWN_SETSCHEDULER | POSIX_SPAWN_SETSCHEDPARAM:
 *   the instance starts directly at SCHED_FIFO 20
 *     https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/p/posix_spawnattr_setschedparam.html
 *   ConnectServerInfo(): pid of the process serving canary/ai/<ver> (still
 *   right after HAM restarted it under a new pid)
 *     https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/connectserverinfo.html
 *
 * Hang killer: kills an instance the supervisor reports as hung (HAM-1);
 * HAM restarts it. HAM attach by pid: ham_ext.c.
 *
 * Usage: model_mgr [-d <canary dir>] [-c <runmask for spawned ctrl_ai>] [-s <ver>]...
 *   -s: spawn <dir>/models/<ver>.cnry at start-up (prio 20, unprivileged, HAM)   (default: the parent of this binary's directory)
 *
 * Copyright 2026 The Canary authors. SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
/* <sys/iofunc.h> before <sys/dispatch.h>, so RESMGR_OCB_T is iofunc_ocb_t (as in the docs' samples) */
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/stat.h>

#include "canary_msg.h"
#include "cnry.h"
#include "ham_ext.h"
#include "ipc.h"
#include "log.h"
#include "params.h"
#include "rt.h"
#include "status.h"

extern char **environ;

enum { F_STATUS, F_DEPLOY, F_ROLLBACK, F_KICK, F_FAULT, F_CONFIG, F_N };
static const struct {
    const char *path;
    mode_t mode;
} g_files[F_N] = {
    [F_STATUS] = {"/dev/canary/status", S_IFNAM | 0444},
    [F_DEPLOY] = {"/dev/canary/deploy", S_IFNAM | 0200},
    [F_ROLLBACK] = {"/dev/canary/rollback", S_IFNAM | 0200},
    [F_KICK] = {"/dev/canary/kick", S_IFNAM | 0200},
    [F_FAULT] = {"/dev/canary/fault", S_IFNAM | 0200},
    [F_CONFIG] = {"/dev/canary/config", S_IFNAM | 0444},
};

static iofunc_attr_t g_attr[F_N];
static char g_text[F_N][16384];
static char g_dir[PATH_MAX];
static uint8_t g_model_buf[256 * 1024];
static uint64_t g_runmask = CANARY_PLATFORM_RUNMASK; /* passed to spawned ctrl_ai (-c) */

static int file_of(const iofunc_attr_t *a)
{
    for (int i = 0; i < F_N; i++)
        if (a == &g_attr[i]) return i;
    return -1;
}

static size_t config_text(char *b, size_t n)
{
    return (size_t)snprintf(b, n,
                            "platform_profile=%s\nplatform_late_us=%d\nperiod_ns=%d\nd_safe_ns=%d\nd_ai_ns=%d\nd_act_ns=%d\nt_recover_ticks=%d\nv1_blame_ticks=%d\n"
                            "du_max=%g\ntheta_max=%g\nx_max=%g\nc_in=%g\nc_max=%g\nc_roa=%g\n"
                            "rollout_steps=%d\nrollout_period_ms=%d\nrho=%g\nr_min=%g\nn_min=%d\nw_eval_ms=%d\n"
                            "t_prob_ms=%d\nverdict_steps=%d\neval_steps_per_tick=%d\ndemo_kick_N=%g\ndemo_kick_ms=%d\n",
                            CANARY_PLATFORM_PROFILE, CANARY_PLATFORM_LATE_US, CANARY_TIMING_PERIOD_NS, CANARY_TIMING_D_SAFE_NS, CANARY_TIMING_D_AI_NS,
                            CANARY_TIMING_D_ACT_NS, CANARY_TIMING_T_RECOVER_TICKS, CANARY_TIMING_V1_BLAME_TICKS,
                            CANARY_ENVELOPE_DU_MAX, CANARY_ENVELOPE_THETA_MAX, CANARY_ENVELOPE_X_MAX, CANARY_LQR_C_IN,
                            CANARY_LQR_C_MAX, CANARY_LQR_C_ROA, CANARY_SHADOW_ROLLOUT_STEPS,
                            CANARY_SHADOW_ROLLOUT_PERIOD_MS, CANARY_SHADOW_RHO, CANARY_SHADOW_R_MIN,
                            CANARY_SHADOW_N_MIN, CANARY_SHADOW_W_EVAL_MS, CANARY_SHADOW_T_PROB_MS,
                            CANARY_SHADOW_VERDICT_STEPS, CANARY_SHADOW_EVAL_STEPS_PER_TICK, CANARY_DEMO_KICK_N,
                            CANARY_DEMO_KICK_MS);
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    int f = file_of(ocb->attr);
    if (f != F_STATUS && f != F_CONFIG) return EBADF;
    if (ocb->offset == 0) {
        /* regenerate the snapshot at the start of every read */
        size_t len = f == F_STATUS ? status_format(g_text[f], sizeof g_text[f], 16)
                                   : config_text(g_text[f], sizeof g_text[f]);
        ocb->attr->nbytes = (off_t)(len < sizeof g_text[f] ? len : sizeof g_text[f] - 1);
    }
    size_t nleft = ocb->offset < ocb->attr->nbytes ? (size_t)(ocb->attr->nbytes - ocb->offset) : 0;
    size_t nbytes = _IO_READ_GET_NBYTES(msg) < nleft ? _IO_READ_GET_NBYTES(msg) : nleft;
    if (nbytes == 0) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return _RESMGR_NPARTS(0);
    }
    SETIOV(ctp->iov, g_text[f] + ocb->offset, nbytes);
    _IO_SET_READ_NBYTES(ctp, nbytes);
    ocb->offset += nbytes;
    return _RESMGR_NPARTS(1);
}

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = '\0';
    size_t i = 0;
    while (s[i] == ' ' || s[i] == '\t') i++;
    if (i) memmove(s, s + i, n - i + 1);
}

static int valid_ver(const char *v)
{
    size_t n = strlen(v);
    if (n == 0 || n >= CANARY_VER_LEN) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = v[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
              c == '.')) {
            return 0;
        }
    }
    return 1;
}

static int name_exists(const char *ver)
{
    char p[96];
    snprintf(p, sizeof p, "/dev/name/local/%s%s", CANARY_NAME_AI_PREFIX, ver);
    return access(p, F_OK) == 0;
}

/* pid of the process that serves canary/ai/<ver>, or -1 */
static pid_t instance_pid(const char *ver)
{
    char name[64];
    snprintf(name, sizeof name, "%s%s", CANARY_NAME_AI_PREFIX, ver);
    int coid = name_open(name, 0);
    if (coid == -1) return -1;
    struct _server_info info;
    pid_t pid = -1;
    if (ConnectServerInfo(0, coid, &info) == coid) pid = info.pid;
    name_close(coid);
    return pid;
}

static int validate_model(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) return errno;
    size_t n = fread(g_model_buf, 1, sizeof g_model_buf, f);
    int more = fgetc(f) != EOF;
    fclose(f);
    if (more) return EFBIG;
    cnry_model_t m;
    int r = cnry_parse(g_model_buf, n, 4, 1, &m);
    if (r != CNRY_OK) {
        LOGE("model_mgr: %s rejected: %s", path, cnry_strerror(r));
        return EINVAL;
    }
    return 0;
}

/*
 * Spawn ctrl_ai for `model` directly as the unprivileged uid/gid (ISO-1:
 * posix_spawnattr_setcred + POSIX_SPAWN_SETCRED) at SCHED_FIFO `prio`, and
 * attach it to HAM by pid with a restart action (HAM-1, ham_ext.c). The log
 * file is opened here, as root, and handed to the child as stdout/stderr.
 *   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/p/posix_spawnattr_setcred.html
 */
static int spawn_instance(const char *model, const char *ver, int prio, pid_t *out)
{
    char bin[PATH_MAX + 16], logp[PATH_MAX + 32];
    snprintf(bin, sizeof bin, "%s/bin/ctrl_ai", g_dir);
    snprintf(logp, sizeof logp, "%s/log/ctrl_ai_%s.log", g_dir, ver);
    char prio_s[8], mask_s[24];
    snprintf(prio_s, sizeof prio_s, "%d", prio);
    snprintf(mask_s, sizeof mask_s, "0x%llx", (unsigned long long)g_runmask);
    char *argv[] = {bin, "-m", (char *)model, "-n", (char *)ver, "-p", prio_s, "-c", mask_s, NULL};

    int logfd = open(logp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (logfd == -1) return errno;
    posix_spawnattr_t a;
    posix_spawn_file_actions_t fa;
    posix_spawnattr_init(&a);
    struct sched_param sp = {.sched_priority = prio};
    posix_spawnattr_setschedpolicy(&a, SCHED_FIFO);
    posix_spawnattr_setschedparam(&a, &sp);
    posix_spawnattr_setflags(&a, POSIX_SPAWN_SETSCHEDULER | POSIX_SPAWN_SETSCHEDPARAM);
    posix_spawnattr_setcred(&a, CANARY_ISO_AI_UID, CANARY_ISO_AI_GID);
    uint32_t xf = 0;
    posix_spawnattr_getxflags(&a, &xf);
    posix_spawnattr_setxflags(&a, xf | POSIX_SPAWN_SETCRED);
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, logfd, 1);
    posix_spawn_file_actions_adddup2(&fa, logfd, 2);
    posix_spawn_file_actions_addclose(&fa, logfd);
    int r = posix_spawn(out, bin, &fa, &a, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&a);
    close(logfd);
    if (r) return r;

    /* HAM restarts it with this line. canary_exec sets uid/gid 1001, no
     * supplementary group and the limits BEFORE exec, so the model process never
     * runs as root, whatever credentials HAM uses (ctrl_ai's own drop stays as
     * defence in depth). Full AI priority: it may be the active model. */
    char line[4 * PATH_MAX];
    snprintf(line, sizeof line, "%s/bin/canary_exec -u %d:%d -a %d -n 4 -c %s -m %s -n %s -c %s", g_dir,
             CANARY_ISO_AI_UID, CANARY_ISO_AI_GID, CANARY_ISO_AI_RLIMIT_AS_MB, bin, model, ver, mask_s);
    ham_ext_attach(ver, *out, line);
    return 0;
}

static int wait_name(const char *ver, int ms)
{
    int waited = 0;
    while (!name_exists(ver) && waited < ms) {
        usleep(20000);
        waited += 20;
    }
    return name_exists(ver) ? waited : -1;
}

/*
 * Warm-up before the shadow starts: a freshly spawned instance answers its
 * first requests late (cold start, HAM attach in the serving thread). With V1
 * blamed at once (timing.v1_blame_ticks = 1) that would reject a good model in
 * its first live check. Send TWIN requests until WARM_OK consecutive replies
 * arrive within D_ai (at most WARM_MAX_MS); otherwise the deploy fails.
 */
#define WARM_OK 5
#define WARM_MAX_MS 2000
static int warm_up(const char *ver, int *tries_out)
{
    char name[64];
    snprintf(name, sizeof name, "%s%s", CANARY_NAME_AI_PREFIX, ver);
    int coid = name_open(name, 0);
    if (coid == -1) return errno;
    int ok = 0, tries = 0;
    uint64_t t_end = rt_now_ns() + (uint64_t)WARM_MAX_MS * 1000000ull;
    while (ok < WARM_OK && rt_now_ns() < t_end) {
        canary_ctrl_req_t req = {CANARY_MSG_CTRL_REQ, CANARY_CTRL_F_TWIN, (uint32_t)++tries, {0, 0, 0, 0}};
        canary_ctrl_rep_t rep;
        long r = ipc_send_deadline(coid, &req, sizeof req, &rep, sizeof rep, CANARY_TIMING_D_AI_NS);
        ok = (r != -1 && rep.status == 0 && rep.seq == req.seq) ? ok + 1 : 0;
        usleep(10000);
    }
    name_close(coid);
    *tries_out = tries;
    return ok >= WARM_OK ? 0 : ETIMEDOUT;
}

/*
 * Raise every thread of the instance to prio.ctrl_ai when its shadow starts.
 * SchedSet(pid, tid, SCHED_FIFO, ...) sets another process's thread:
 *   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/s/schedset.html
 * Thread ids start at 1; stop at the first id that does not exist (ESRCH).
 */
static int raise_instance(pid_t pid)
{
    struct sched_param sp = {.sched_priority = CANARY_PRIO_CTRL_AI};
    int n = 0;
    for (int tid = 1; tid <= 8; tid++) {
        if (SchedSet(pid, tid, SCHED_FIFO, &sp) == -1) {
            if (errno == ESRCH) break;
            return errno;
        }
        n++;
    }
    return n > 0 ? 0 : ESRCH;
}

static int do_deploy(char *arg)
{
    char path[PATH_MAX];
    if (realpath(arg, path) == NULL) return errno;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    size_t bl = strlen(base);
    if (bl < 6 || strcmp(base + bl - 5, ".cnry") != 0) return EINVAL;
    char ver[CANARY_VER_LEN];
    if (bl - 5 >= sizeof ver) return EINVAL;
    memcpy(ver, base, bl - 5);
    ver[bl - 5] = '\0';
    if (!valid_ver(ver)) return EINVAL;
    int e = validate_model(path);
    if (e) return e;

    pid_t spawned = -1;
    if (name_exists(ver)) {
        LOGI("model_mgr: %s already running (pid %d), reusing it", ver, (int)instance_pid(ver));
    } else {
        pid_t pid;
        /* load and warm up below the active model (prio.ctrl_ai_load < prio.ctrl_ai), so a
         * new instance's start-up cannot take CPU from the model in command */
        e = spawn_instance(path, ver, CANARY_PRIO_CTRL_AI_LOAD, &pid);
        if (e) {
            LOGE("model_mgr: posix_spawn ctrl_ai for %s: %s", ver, strerror(e));
            return e;
        }
        int waited = wait_name(ver, 3000);
        if (waited < 0) {
            LOGE("model_mgr: %s (pid %d) did not register in 3 s", ver, (int)pid);
            ham_ext_detach(ver);
            kill(pid, SIGTERM);
            return ETIMEDOUT;
        }
        LOGI("model_mgr: spawned ctrl_ai %s (pid %d, prio %d) in %d ms", ver, (int)pid, CANARY_PRIO_CTRL_AI_LOAD, waited);
        spawned = pid;
    }
    int tries = 0;
    e = warm_up(ver, &tries);
    if (e) {
        LOGE("model_mgr: %s did not answer %d requests in a row within D_ai (%d tries)", ver, WARM_OK, tries);
        return e;
    }
    LOGI("model_mgr: %s warm: %d consecutive on-time replies after %d requests", ver, WARM_OK, tries);
    if (spawned > 0) {
        e = raise_instance(spawned);
        if (e) {
            LOGE("model_mgr: raising %s (pid %d) to prio %d: %s", ver, (int)spawned, CANARY_PRIO_CTRL_AI, strerror(e));
            return e;
        }
        LOGI("model_mgr: %s raised from prio %d to %d for its shadow", ver, CANARY_PRIO_CTRL_AI_LOAD, CANARY_PRIO_CTRL_AI);
    }
    e = ipc_sup_cmd(CANARY_SUP_CMD_SET_SHADOW, ver);
    if (e) {
        LOGE("model_mgr: SET_SHADOW %s: %s", ver, strerror(e));
        return e;
    }
    LOGI("model_mgr: deployed %s -> shadow", path);
    return 0;
}

static int do_kick(char *arg)
{
    char *end;
    double f = strtod(arg, &end);
    if (end == arg || !(f > -1000.0 && f < 1000.0)) return EINVAL;
    long ms = strtol(end, NULL, 10);
    if (ms <= 0) ms = CANARY_DEMO_KICK_MS;
    if (ms > 5000) return EINVAL;
    canary_plant_kick_t k = {CANARY_MSG_PLANT_KICK, 0, (uint32_t)ms, f};
    int coid = name_open(CANARY_NAME_PLANT, 0);
    if (coid == -1) return errno;
    canary_status_rep_t rep;
    int e = 0;
    if (ipc_send_deadline(coid, &k, sizeof k, &rep, sizeof rep, 100000000ull) == -1) e = errno;
    name_close(coid);
    if (!e) LOGI("model_mgr: kick %.2f N for %ld ms", f, ms);
    return e;
}

static int do_fault(char *arg)
{
    char ver[CANARY_VER_LEN + 1], what[16];
    if (sscanf(arg, "%16s %15s", ver, what) != 2 || !valid_ver(ver)) return EINVAL;
    int sig;
    if (strcmp(what, "hang") == 0) sig = SIGUSR1;
    else if (strcmp(what, "clear") == 0) sig = SIGUSR2;
    else if (strcmp(what, "crash") == 0) sig = SIGSEGV;
    else return ENOTSUP; /* nan, spike, slow, open_actuator: AI-5 */
    pid_t pid = instance_pid(ver);
    if (pid <= 0) return ENOENT;
    if (kill(pid, sig) == -1) return errno;
    LOGW("model_mgr: fault %s -> %s (pid %d)", what, ver, (int)pid);
    return 0;
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    size_t nbytes = _IO_WRITE_GET_NBYTES(msg);
    if (nbytes > (size_t)ctp->info.srcmsglen - (size_t)ctp->offset - sizeof(io_write_t)) return EBADMSG;
    char buf[PATH_MAX + 32];
    if (nbytes >= sizeof buf) return E2BIG;
    if (resmgr_msgget(ctp, buf, nbytes, sizeof(msg->i)) == -1) return errno;
    buf[nbytes] = '\0';
    trim(buf);

    int e;
    switch (file_of(ocb->attr)) {
    case F_DEPLOY: e = do_deploy(buf); break;
    case F_ROLLBACK: e = strcmp(buf, "1") == 0 ? ipc_sup_cmd(CANARY_SUP_CMD_ROLLBACK, NULL) : EINVAL; break;
    case F_KICK: e = do_kick(buf); break;
    case F_FAULT: e = do_fault(buf); break;
    default: e = EBADF;
    }
    if (e) return e;
    _IO_SET_WRITE_NBYTES(ctp, nbytes);
    ocb->attr->flags |= IOFUNC_ATTR_MTIME | IOFUNC_ATTR_CTIME;
    return _RESMGR_NPARTS(0);
}

/*
 * Hang killer (HAM-1, availability). The supervisor publishes a kill request
 * (hang_seq, hang_pid) when the active model has ham.hang_kill_v1 blamed
 * timeouts in a row; this thread polls it every ham.hang_poll_ms, checks that
 * the pid really is a ctrl_ai (/proc/<pid>/exefile), and sends SIGKILL. HAM
 * sees the death and restarts the instance; the supervisor reconnects.
 */
static uint64_t g_kills;

static int is_ctrl_ai(pid_t pid)
{
    char p[64], exe[PATH_MAX];
    snprintf(p, sizeof p, "/proc/%d/exefile", (int)pid);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    size_t n = fread(exe, 1, sizeof exe - 1, f);
    fclose(f);
    exe[n] = '\0';
    n = strlen(exe); /* the file may carry a trailing NUL */
    while (n > 0 && (exe[n - 1] == ' ' || exe[n - 1] == '\n')) exe[--n] = '\0';
    return n >= 8 && strcmp(exe + n - 8, "/ctrl_ai") == 0;
}

static void *hang_killer(void *arg)
{
    (void)arg;
    rt_set_fifo(CANARY_PRIO_MODEL_MGR);
    uint64_t seen = 0;
    int first = 1;
    for (;;) {
        usleep(CANARY_HAM_HANG_POLL_MS * 1000);
        const canary_shm_t *ss = ipc_shm_open_ro(CANARY_SHM_SUP);
        if (!ss) continue;
        canary_sup_metrics_t m;
        int ok = canary_seq_read(ss, &m, sizeof m, 20) == 0;
        ipc_shm_close_ro(ss);
        if (!ok) continue;
        if (first || m.hang_seq < seen) { /* (re)started supervisor: do not act on old requests */
            seen = m.hang_seq;
            first = 0;
            continue;
        }
        if (m.hang_seq == seen) continue;
        seen = m.hang_seq;
        pid_t pid = (pid_t)m.hang_pid;
        if (pid <= 0 || !is_ctrl_ai(pid)) {
            LOGW("model_mgr: kill request #%llu for %s: pid %d is not a ctrl_ai, ignored", (unsigned long long)seen,
                 m.hang_ver, (int)pid);
            fprintf(stderr, "model_mgr: kill request for pid %d ignored (not a ctrl_ai)\n", (int)pid);
            continue;
        }
        int r = kill(pid, SIGKILL);
        g_kills++;
        LOGW("model_mgr: %s (pid %d) hung: SIGKILL %s (kill #%llu); HAM restarts it", m.hang_ver, (int)pid,
             r == 0 ? "sent" : strerror(errno), (unsigned long long)g_kills);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    int opt;
    const char *startup[8];
    int n_startup = 0;
    g_dir[0] = '\0';
    while ((opt = getopt(argc, argv, "d:c:s:")) != -1) {
        if (opt == 'd') snprintf(g_dir, sizeof g_dir, "%s", optarg);
        if (opt == 'c') g_runmask = strtoull(optarg, NULL, 0);
        if (opt == 's' && n_startup < 8 && valid_ver(optarg)) startup[n_startup++] = optarg;
    }
    if (g_dir[0] == '\0') {
        /* <dir>/bin/model_mgr -> <dir> */
        char self[PATH_MAX];
        if (realpath(argv[0], self) == NULL) snprintf(self, sizeof self, "/data/canary/bin/model_mgr");
        char *s = strrchr(self, '/');
        if (s) *s = '\0';
        s = strrchr(self, '/');
        if (s) *s = '\0';
        snprintf(g_dir, sizeof g_dir, "%s", self);
    }
    log_init("model_mgr");
    signal(SIGCHLD, SIG_IGN); /* spawned instances are reaped automatically */
    /* ISO-1: a child spawned with posix_spawnattr_setcred() keeps the parent's
     * supplementary groups (measured: group 0). model_mgr is root and needs
     * no group, so it clears its own list and every instance starts with none. */
    if (setgroups(0, NULL) == -1) fprintf(stderr, "model_mgr: setgroups: %s\n", strerror(errno));

    /* -s <ver>: instances to run from the start (e.g. the start-up active model),
     * at the full AI priority, unprivileged and watched by HAM like any other */
    for (int i = 0; i < n_startup; i++) {
        char model[PATH_MAX + 64];
        snprintf(model, sizeof model, "%s/models/%s.cnry", g_dir, startup[i]);
        pid_t pid;
        int e = validate_model(model);
        if (!e) e = spawn_instance(model, startup[i], CANARY_PRIO_CTRL_AI, &pid);
        if (e) {
            fprintf(stderr, "model_mgr: start-up instance %s: %s\n", startup[i], strerror(e));
            continue;
        }
        int waited = wait_name(startup[i], 3000);
        LOGI("model_mgr: start-up instance %s (pid %d, prio %d, uid %d) %s in %d ms", startup[i], (int)pid,
             CANARY_PRIO_CTRL_AI, CANARY_ISO_AI_UID, waited < 0 ? "did NOT register" : "registered", waited);
    }
    pthread_t killer;
    pthread_create(&killer, NULL, hang_killer, NULL);

    dispatch_t *dpp = dispatch_create();
    if (dpp == NULL) {
        fprintf(stderr, "model_mgr: dispatch_create: %s\n", strerror(errno));
        return 1;
    }
    resmgr_attr_t ra;
    memset(&ra, 0, sizeof ra);
    ra.nparts_max = 1;
    ra.msg_max_size = 2048;
    static resmgr_connect_funcs_t cf;
    static resmgr_io_funcs_t iof;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof);
    iof.read = io_read;
    iof.write = io_write;
    for (int i = 0; i < F_N; i++) {
        iofunc_attr_init(&g_attr[i], g_files[i].mode, NULL, NULL);
        if (resmgr_attach(dpp, &ra, g_files[i].path, _FTYPE_ANY, 0, &cf, &iof, &g_attr[i]) == -1) {
            fprintf(stderr, "model_mgr: resmgr_attach %s: %s\n", g_files[i].path, strerror(errno));
            return 1;
        }
    }
    int r = rt_set_fifo(CANARY_PRIO_MODEL_MGR);
    if (r != 0) fprintf(stderr, "model_mgr: SCHED_FIFO %d: %s\n", CANARY_PRIO_MODEL_MGR, strerror(r));
    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    LOGI("model_mgr: /dev/canary ready (dir %s)", g_dir);
    fprintf(stderr, "model_mgr: /dev/canary ready (prio %d, dir %s)\n", CANARY_PRIO_MODEL_MGR, g_dir);
    volatile int *stop = rt_install_stop_handler();
    while (!*stop) {
        dispatch_context_t *c = dispatch_block(ctp);
        if (c == NULL) {
            if (errno == EINTR) continue;
            break;
        }
        ctp = c;
        dispatch_handler(ctp);
    }
    LOGI("model_mgr: stopped");
    return 0;
}
