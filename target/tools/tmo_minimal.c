/*
 * tmo_minimal - QNX-3 / SUP-2 root cause, outside Canary: when does a
 * TimerTimeout() deadline on MsgSend() fail to unblock the client?
 *
 * A server process (fork, SCHED_FIFO 20) receives on a channel created with
 * the same flags as ctrl_ai's (_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_DISCONNECT |
 * _NTO_CHF_COID_DISCONNECT = 0x49, no _NTO_CHF_UNBLOCK). The client (this
 * process, SCHED_FIFO 55) sends with TimerTimeout(SEND | REPLY, D). CPU loads
 * are SCHED_FIFO 40 threads, one pinned to every CPU; each one ends by itself
 * at a fixed time, so the shell gets the CPUs back. The cases:
 *   A  no load, the server idle in MsgReceive            (control)
 *   B  SEND phase: the server is busy with another request (not receiving),
 *      loads on every CPU: the client is queued (SEND-blocked)
 *   C  REPLY phase, the server already ran: it received the request, ran, and
 *      is blocked in nanosleep() before replying; loads start 1 ms later
 *   D  REPLY phase, the server never ran: loads on every CPU first, then the
 *      request; the server was RECEIVE-blocked, the message makes it READY at
 *      its fixed 20 and it cannot run until the loads end
 *   E  as D, without _NTO_CHF_FIXED_PRIORITY (0x48): the server inherits 55
 * In D a thread at FIFO 50 (above the loads) reads, halfway through, the state
 * and priority of the client's main thread and of the server thread from
 * procfs (devctl DCMD_PROC_TIDSTATUS; spawning pidin would itself starve).
 *
 * Usage (root): tmo_minimal [-d deadline_us] [-l load_ms]     (defaults 3000, 1500)
 *
 * QNX SDP 8.0 references:
 *   ChannelCreate() flags: https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/channelcreate.html
 *   TimerTimeout():        https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/timertimeout.html
 *   MsgSend() states:      https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/m/msgsend.html
 *   ThreadCtl(_NTO_TCTL_RUNMASK): https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/threadctl.html
 *   DCMD_PROC_TIDSTATUS:   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.prog/topic/process_DCMD_PROC_TIDSTATUS.html
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#include <sys/states.h>
#include <sys/syspage.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define FLAGS_AI (_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_DISCONNECT | _NTO_CHF_COID_DISCONNECT)
#define FLAGS_INHERIT (_NTO_CHF_DISCONNECT | _NTO_CHF_COID_DISCONNECT)
#define MAX_CPUS 32

enum { CMD_NOW = 1, CMD_HOLD = 2 };
typedef struct {
    uint32_t cmd;
    uint32_t hold_ms;
} req_t;

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void sleep_until(uint64_t t)
{
    struct timespec ts = {(time_t)(t / 1000000000ull), (long)(t % 1000000000ull)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {
    }
}

static void set_fifo(int prio)
{
    struct sched_param sp = {.sched_priority = prio};
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
}

/* ---- server (child process) ---- */
static void server(int fd, unsigned flags)
{
    int chid = ChannelCreate(flags);
    if (write(fd, &chid, sizeof chid) != (ssize_t)sizeof chid) _exit(1);
    close(fd);
    set_fifo(20);
    for (;;) {
        req_t r;
        rcvid_t id = MsgReceive(chid, &r, sizeof r, NULL);
        if (id <= 0) continue; /* error or pulse */
        if (r.cmd == CMD_HOLD) {
            struct timespec ts = {(time_t)(r.hold_ms / 1000u), (long)(r.hold_ms % 1000u) * 1000000L};
            nanosleep(&ts, NULL);
        }
        MsgReply(id, 0, &r, sizeof r);
    }
}

static pid_t start_server(unsigned flags, int *coid)
{
    int p[2];
    if (pipe(p) == -1) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        close(p[0]);
        server(p[1], flags);
        _exit(0);
    }
    close(p[1]);
    int chid = -1;
    if (read(p[0], &chid, sizeof chid) != (ssize_t)sizeof chid) chid = -1;
    close(p[0]);
    *coid = chid == -1 ? -1 : ConnectAttach(0, pid, chid, _NTO_SIDE_CHANNEL, 0);
    return pid;
}

static void stop_server(pid_t pid, int coid)
{
    ConnectDetach(coid);
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
}

/* ---- CPU loads: one FIFO 40 thread per CPU, bounded in time ---- */
typedef struct {
    int cpu;
    uint64_t start, end;
    pthread_t th;
} load_t;
static load_t g_load[MAX_CPUS];
static int g_ncpu;

static void *load_fn(void *a)
{
    load_t *l = a;
    set_fifo(40);
    ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)(1u << l->cpu));
    sleep_until(l->start);
    volatile uint64_t n = 0;
    while (now_ns() < l->end) n++;
    return NULL;
}

static void loads_start(uint64_t start, uint64_t end)
{
    for (int i = 0; i < g_ncpu; i++) {
        g_load[i] = (load_t){.cpu = i, .start = start, .end = end};
        pthread_create(&g_load[i].th, NULL, load_fn, &g_load[i]);
    }
}

static void loads_join(void)
{
    for (int i = 0; i < g_ncpu; i++) pthread_join(g_load[i].th, NULL);
}

/* ---- thread state from above the loads (procfs, no process spawn) ---- */
static const char *state_name(unsigned st)
{
    static const char *n[] = {"DEAD", "RUNNING", "READY", "STOPPED", "SEND", "RECEIVE", "REPLY", "MQ_SEND",
                              "MQ_RECEIVE", "WAITPAGE", "SIGSUSPEND", "SIGWAITINFO", "NANOSLEEP", "MUTEX",
                              "CONDVAR", "JOIN"};
    return st < sizeof n / sizeof n[0] ? n[st] : "?";
}

static void show_thread(const char *who, pid_t pid, int tid)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/as", (int)pid);
    int fd = open(path, O_RDONLY);
    if (fd == -1) {
        printf("    %s: open %s: %s\n", who, path, strerror(errno));
        return;
    }
    procfs_status st;
    memset(&st, 0, sizeof st);
    st.tid = tid;
    int e = devctl(fd, DCMD_PROC_TIDSTATUS, &st, sizeof st, NULL);
    close(fd);
    if (e != EOK) printf("    %s: DCMD_PROC_TIDSTATUS: %s\n", who, strerror(e));
    else
        printf("    %s (pid %d tid %d): %s, priority %u (real %u)\n", who, (int)pid, tid, state_name(st.state),
               (unsigned)st.priority, (unsigned)st.real_priority);
}

typedef struct {
    uint64_t at;
    pid_t server;
    pthread_t th;
} probe_t;

static void *probe_fn(void *a)
{
    probe_t *p = a;
    set_fifo(50);
    sleep_until(p->at);
    printf("    -- halfway through the load (read at FIFO 50) --\n");
    show_thread("client main thread", getpid(), 1);
    show_thread("server thread     ", p->server, 1);
    fflush(stdout);
    return NULL;
}

/* ---- the measured send ---- */
static uint64_t g_deadline_us = 3000;

static void timed_send(const char *label, int coid, uint32_t cmd, uint32_t hold_ms)
{
    req_t r = {cmd, hold_ms}, rep;
    uint64_t t = g_deadline_us * 1000u;
    uint64_t t0 = now_ns();
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &t, NULL);
    long ret = MsgSend(coid, &r, sizeof r, &rep, sizeof rep);
    int e = errno;
    double us = (double)(now_ns() - t0) / 1e3;
    printf("%s: MsgSend %s after %.1f us (deadline %llu us)\n", label, ret == -1 ? strerror(e) : "ok", us,
           (unsigned long long)g_deadline_us);
    fflush(stdout);
}

typedef struct {
    int coid;
    uint32_t hold_ms;
} busy_t;

static void *busy_fn(void *a)
{
    busy_t *b = a;
    req_t r = {CMD_HOLD, b->hold_ms}, rep;
    MsgSend(b->coid, &r, sizeof r, &rep, sizeof rep);
    return NULL;
}

int main(int argc, char **argv)
{
    uint64_t load_ms = 1500;
    int opt;
    while ((opt = getopt(argc, argv, "d:l:")) != -1) {
        if (opt == 'd') g_deadline_us = strtoull(optarg, NULL, 10);
        else if (opt == 'l') load_ms = strtoull(optarg, NULL, 10);
        else {
            fprintf(stderr, "usage: tmo_minimal [-d deadline_us] [-l load_ms]\n");
            return 2;
        }
    }
    g_ncpu = _syspage_ptr->num_cpu;
    if (g_ncpu > MAX_CPUS) g_ncpu = MAX_CPUS;
    set_fifo(55);
    const uint64_t L = load_ms * 1000000ull;
    printf("tmo_minimal: client FIFO 55, server FIFO 20, %d CPU(s), FIFO 40 load on each CPU for %llu ms\n", g_ncpu,
           (unsigned long long)load_ms);

    int coid;
    pid_t srv = start_server(FLAGS_AI, &coid);
    if (srv == -1 || coid == -1) {
        perror("server");
        return 1;
    }
    printf("server channel flags 0x%x (FIXED_PRIORITY|DISCONNECT|COID_DISCONNECT, as ctrl_ai; no UNBLOCK)\n",
           FLAGS_AI);
    usleep(100000);

    /* A: control */
    timed_send("A  no load", coid, CMD_NOW, 0);

    /* B: SEND phase - the server is busy with another client's request */
    {
        busy_t b = {coid, 2000};
        pthread_t th;
        pthread_create(&th, NULL, busy_fn, &b);
        usleep(50000);
        uint64_t t = now_ns();
        loads_start(t, t + L);
        timed_send("B  SEND phase (server busy, client queued), loads on every CPU", coid, CMD_NOW, 0);
        loads_join();
        pthread_join(th, NULL);
    }

    /* C: REPLY phase - the server received, ran, and is blocked before replying */
    {
        uint64_t t = now_ns();
        loads_start(t + 1000000ull, t + 1000000ull + L);
        timed_send("C  REPLY phase, server already ran (blocked in nanosleep), loads from +1 ms", coid, CMD_HOLD,
                   2000);
        loads_join();
        usleep(700000); /* the 2 s hold ends */
    }

    /* D: REPLY phase - the message wakes the RECEIVE-blocked server, which cannot run */
    {
        uint64_t t = now_ns();
        loads_start(t, t + L);
        probe_t p = {.at = t + L / 2, .server = srv};
        pthread_create(&p.th, NULL, probe_fn, &p);
        usleep(1000); /* the loads own every CPU now; this thread (55) still runs */
        timed_send("D  REPLY phase, server woken by the message but never ran, loads on every CPU", coid, CMD_NOW,
                   0);
        loads_join();
        pthread_join(p.th, NULL);
    }
    stop_server(srv, coid);

    /* E: as D, priority inheritance (no _NTO_CHF_FIXED_PRIORITY) */
    srv = start_server(FLAGS_INHERIT, &coid);
    usleep(100000);
    {
        uint64_t t = now_ns();
        loads_start(t, t + L);
        usleep(1000);
        timed_send("E  as D, channel without FIXED_PRIORITY (server inherits 55)", coid, CMD_NOW, 0);
        loads_join();
    }
    stop_server(srv, coid);
    return 0;
}
