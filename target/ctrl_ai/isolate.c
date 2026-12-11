/*
 * isolate.c - isolation of a ctrl_ai instance (ISO-1).
 *
 * Start-up sequence (main.c). model_mgr spawns the instance directly as the
 * unprivileged uid (posix_spawnattr_setcred), and HAM restarts it through
 * canary_exec, which sets the same uid first; the drop below only acts if it
 * were ever started as root (a second line of defence):
 *          iso_limits()      RLIMIT_AS, RLIMIT_CORE = 0, RLIMIT_NOFILE (start-up)
 *          name_attach()     (allowed without privileges)
 *          iso_drop()        as root: setgroups(0, NULL) -> setgid() -> setuid();
 *                            either way: identity checked, no supplementary group,
 *                            then procmgr_ability(): deny + lock everything
 *   uid:   load the model    the untrusted input is read only now
 *   uid:   iso_seal_fds()    FD_CLOEXEC on every fd, RLIMIT_NOFILE = fds in use, no free slot
 *
 * QNX SDP 8.0 docs:
 *   setrlimit (RLIMIT_AS, RLIMIT_CORE, RLIMIT_NOFILE)
 *     https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/s/setrlimit.html
 *   setuid / setgid (as root: real, effective and saved ids)
 *     https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/s/setuid.html
 *   procmgr_ability(0, PROCMGR_ADN_* | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_EOL):
 *   "the operations are performed on all the unlocked abilities that you didn't specify"
 *     https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/p/procmgr_ability.html
 *   abilities table (priority: only above the unprivileged maximum, 63 by default)
 *     https://www.qnx.com/developers/docs/8.0/com.qnx.doc.security.system/topic/manual/abilities.html
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include "isolate.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/procmgr.h>
#include <sys/resource.h>

#include "params.h"

/* start-up fds: 0-2 stdio, 3 the model file while it is read (measured with
 * `pidin -p ctrl_ai fds`; the instance holds no HAM connection) */
#define NOFILE_STARTUP 4

static int set_limit(int res, rlim_t v)
{
    struct rlimit rl = {v, v};
    return setrlimit(res, &rl) == -1 ? errno : 0;
}

int iso_limits(void)
{
    int e = set_limit(RLIMIT_AS, (rlim_t)CANARY_ISO_AI_RLIMIT_AS_MB * 1024u * 1024u);
    if (!e) e = set_limit(RLIMIT_CORE, 0);
    if (!e) e = set_limit(RLIMIT_NOFILE, NOFILE_STARTUP);
    return e;
}

static const char *g_why = "";

const char *iso_why(void)
{
    return g_why;
}

#define FAIL(e, why)  \
    do {              \
        g_why = why;  \
        return (e);   \
    } while (0)

int iso_drop(uid_t uid, gid_t gid)
{
    if (geteuid() == 0) {
        if (setgroups(0, NULL) == -1) FAIL(errno, "setgroups");
        if (setgid(gid) == -1) FAIL(errno, "setgid");
        if (setuid(uid) == -1) FAIL(errno, "setuid");
    }
    {
        /* a supplementary list that only repeats the primary group grants
         * nothing extra; any other group (e.g. inherited from root) does */
        static char why[96];
        gid_t g[16];
        int n = getgroups(16, g);
        if (n < 0) FAIL(errno, "getgroups");
        for (int i = 0; i < n; i++) {
            if (g[i] != gid) {
                snprintf(why, sizeof why, "supplementary group %d present (%d in the list)", (int)g[i], n);
                FAIL(EPERM, why);
            }
        }
    }
    if (getuid() != uid || geteuid() != uid || getgid() != gid || getegid() != gid) FAIL(EPERM, "wrong uid/gid");
    if (setuid(0) != -1 || seteuid(0) != -1 || geteuid() == 0) FAIL(EPERM, "root can be regained");
    /* deny and lock every ability, in both domains (we are non-root for good) */
    if (procmgr_ability(0, PROCMGR_ADN_NONROOT | PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK |
                               PROCMGR_AID_EOL) != EOK) {
        FAIL(errno ? errno : EPERM, "procmgr_ability");
    }
    return 0;
}

int iso_seal_fds(void)
{
    /* RLIMIT_NOFILE caps the fd *number*, so a free slot below the limit
     * would still accept a new open(): every slot up to the highest fd in use
     * is kept occupied. stdin stays /dev/null read-only (harmless) instead of
     * being closed, and any other hole is filled with it. */
    int top = -1;
    for (int fd = 0; fd < NOFILE_STARTUP; fd++)
        if (fcntl(fd, F_GETFD) != -1) top = fd;
    for (int fd = 0; fd < top; fd++) {
        if (fcntl(fd, F_GETFD) == -1 && open("/dev/null", O_RDONLY) == -1) return errno;
    }
    for (int fd = 0; fd <= top; fd++) {
        int fl = fcntl(fd, F_GETFD);
        if (fl == -1) continue;
        if (fcntl(fd, F_SETFD, fl | FD_CLOEXEC) == -1) return errno;
    }
    /* no new file descriptor from now on */
    return set_limit(RLIMIT_NOFILE, (rlim_t)(top + 1));
}

static int fails;

static void report(int ok, const char *what, const char *detail)
{
    printf("%s: %s%s%s\n", ok ? "PASS" : "FAIL", what, detail[0] ? " - " : "", detail);
    if (!ok) fails++;
}

int iso_selftest(int started_as_root)
{
    char d[160];
    fails = 0;
    report(!started_as_root, "never ran as root (started with uid 1001)",
           started_as_root ? "STARTED AS ROOT and dropped (allowed only as a fallback)" : "");

    /* identity */
    snprintf(d, sizeof d, "uid %d euid %d gid %d egid %d, %d supplementary group(s)", (int)getuid(), (int)geteuid(),
             (int)getgid(), (int)getegid(), getgroups(0, NULL));
    report(getuid() == CANARY_ISO_AI_UID && geteuid() == CANARY_ISO_AI_UID && getgid() == CANARY_ISO_AI_GID &&
               getgroups(0, NULL) == 0,
           "unprivileged identity", d);

    /* back to root */
    int r1 = setuid(0), e1 = errno, r2 = seteuid(0), r3 = setreuid(0, 0);
    snprintf(d, sizeof d, "setuid(0) %s (errno %d), seteuid(0) %s, setreuid(0,0) %s", r1 ? "fails" : "WORKS", e1,
             r2 ? "fails" : "WORKS", r3 ? "fails" : "WORKS");
    report(r1 == -1 && r2 == -1 && r3 == -1 && geteuid() != 0, "cannot get root back", d);

    /* priority: the unprivileged range is 1..63 (procnto -P); abilities only
     * control what is above it */
    struct sched_param sp;
    int pol, maxok = 0;
    static const int probe[] = {21, 30, 50, 55, 60, 63, 64, 100};
    char got[96] = "";
    for (unsigned i = 0; i < sizeof probe / sizeof probe[0]; i++) {
        sp.sched_priority = probe[i];
        int r = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
        if (r == 0) maxok = probe[i];
        size_t n = strlen(got);
        snprintf(got + n, sizeof got - n, "%s%d:%s", n ? " " : "", probe[i], r == 0 ? "ok" : "denied");
    }
    sp.sched_priority = CANARY_PRIO_CTRL_AI;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    pthread_getschedparam(pthread_self(), &pol, &sp);
    snprintf(d, sizeof d, "%s; highest accepted %d; back at %d", got, maxok, sp.sched_priority);
    /* closed by the image: procnto -P 21 makes 1..20 the unprivileged range */
    report(maxok <= CANARY_PRIO_CTRL_AI, "cannot raise its priority above prio.ctrl_ai (procnto -P 21)", d);
    report(maxok < 64, "cannot reach privileged priorities (> 63)", d);

    /* physical memory */
    void *p = mmap_device_memory(NULL, 4096, PROT_READ | PROT_NOCACHE, 0, 0xA0000);
    int e2 = errno;
    snprintf(d, sizeof d, "mmap_device_memory(0xA0000) %s (errno %d)", p == MAP_FAILED ? "fails" : "WORKS", e2);
    report(p == MAP_FAILED, "cannot map physical memory", d);
    if (p != MAP_FAILED) munmap_device_memory(p, 4096);

    /* spawn */
    pid_t child;
    char *av[] = {"/proc/boot/true", NULL};
    char *ev[] = {NULL};
    int r4 = posix_spawn(&child, av[0], NULL, NULL, av, ev);
    snprintf(d, sizeof d, "posix_spawn(true) %s (%d)", r4 ? "fails" : "WORKS", r4);
    report(r4 != 0, "cannot spawn processes", d);

    /* /dev/canary */
    int fd = open("/dev/canary/deploy", O_WRONLY);
    int e3 = errno;
    snprintf(d, sizeof d, "open(/dev/canary/deploy, O_WRONLY) %s (errno %d)", fd == -1 ? "fails" : "WORKS", e3);
    report(fd == -1, "cannot write /dev/canary", d);
    if (fd != -1) close(fd);

    /* limits */
    struct rlimit core, nof, as;
    getrlimit(RLIMIT_CORE, &core);
    getrlimit(RLIMIT_NOFILE, &nof);
    getrlimit(RLIMIT_AS, &as);
    snprintf(d, sizeof d, "CORE %llu, NOFILE %llu, AS %llu MB", (unsigned long long)core.rlim_cur,
             (unsigned long long)nof.rlim_cur, (unsigned long long)(as.rlim_cur >> 20));
    report(core.rlim_cur == 0 && nof.rlim_cur <= NOFILE_STARTUP && as.rlim_cur == (rlim_t)CANARY_ISO_AI_RLIMIT_AS_MB << 20,
           "resource limits", d);
    struct rlimit up = {nof.rlim_cur + 8, nof.rlim_max + 8};
    int r5 = setrlimit(RLIMIT_NOFILE, &up);
    report(r5 == -1, "cannot raise its limits", r5 == -1 ? "setrlimit(NOFILE + 8) fails" : "setrlimit(NOFILE + 8) WORKS");
    int fd2 = open("/dev/null", O_RDONLY);
    report(fd2 == -1, "cannot open new files", fd2 == -1 ? "open(/dev/null) fails (EMFILE)" : "open(/dev/null) WORKS");
    if (fd2 != -1) close(fd2);

    /* open fds */
    char fds[128] = "";
    int cloexec_all = 1;
    for (int i = 0; i < 16; i++) {
        int fl = fcntl(i, F_GETFD);
        if (fl == -1) continue;
        if (!(fl & FD_CLOEXEC)) cloexec_all = 0;
        size_t n = strlen(fds);
        snprintf(fds + n, sizeof fds - n, "%s%d%s", n ? " " : "", i, (fl & FD_CLOEXEC) ? "(cloexec)" : "");
    }
    int stdin_ro = (fcntl(0, F_GETFL) & O_ACCMODE) == O_RDONLY;
    report(cloexec_all && stdin_ro, "fds: every fd FD_CLOEXEC, stdin read-only", fds);
    fflush(stdout);
    return fails;
}
