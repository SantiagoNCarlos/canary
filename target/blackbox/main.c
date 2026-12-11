/*
 * blackbox - persists Canary's flight recorder (BB-2). Prio 40.
 *
 * The supervisor writes the black box ring in shared memory (/canary_bb,
 * common/canary_bb.h): one SHA-256-chained record per tick and per event. The
 * ring outlives the supervisor; this process turns it into files under
 * <dir>/bb/ that host/bbverify.py checks:
 *
 *   event dumps     when an important event record appears (ROLLBACK, REJECT,
 *                   HAM, LOST, a blamed SAFE, a GUILTY rule (c) verdict), the
 *                   window from 10 s before it to 5 s after it:
 *                   <seq>_<event>.bin; the newest MAX_EVENT_DUMPS are kept
 *   supervisor lost the ring stops advancing for LOST_MS while it was moving
 *                   (supervisor killed or hung): the last 15 s at once,
 *                   <seq>_supervisor-lost.bin, and pending event dumps are
 *                   flushed. HAM usually restarts a killed supervisor sooner
 *                   than LOST_MS: its START record (BB_START_RESTARTED) then
 *                   triggers the same dump, the last 15 s before it
 *   periodic        every PERIODIC_MS, latest.bin = the last 15 s
 *   on stop         (SIGTERM) a pending event dump is written with what there is,
 *                   and latest.bin once more
 *
 * External anchor (BB-3): every ANCHOR_MS the seq and hash of the newest
 * record are published outside the box, in slog2 ("blackbox: anchor seq N
 * hash H") and as a UDP datagram to the telemetry host (same port as
 * telemetry, a line "CNRYA seq= tick= t_ns= hash="). A dump whose records
 * disagree with an anchor published earlier was rewritten, even if its own
 * chain is consistent (host/bbverify.py --anchors).
 *
 * Files are written to a temporary name and renamed, so a reader never sees a
 * half-written dump. Reading the ring never blocks the supervisor (single
 * writer, readers copy and check seq; canary_bb.c).
 *
 * Permissions: <dir>/bb is 0700 and every dump 0600 (root only); the ring
 * itself, /canary_bb, is created 0600 by the supervisor.
 *
 * Usage: blackbox [-d <canary dir>]
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netinet/in.h>
#include <sys/neutrino.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include "canary_bb.h"
#include "canary_msg.h"
#include "ipc.h"
#include "log.h"
#include "params.h"
#include "rt.h"

#define POLL_MS 50
#define PRE_RECORDS 1000  /* 10 s before the event */
#define POST_RECORDS 500  /* 5 s after it */
#define MAX_WINDOW 4000
#define LAST_RECORDS 1500 /* 15 s */
#define LOST_MS 300
#define PERIODIC_MS 5000
#define MAX_EVENT_DUMPS 20
#define ANCHOR_MS 1000
#define PULSE (_PULSE_CODE_MINAVAIL + 1)

static char g_dir[PATH_MAX];
static canary_bb_rec_t g_buf[MAX_WINDOW];

static const char *ev_name(unsigned t)
{
    static const char *n[] = {"NONE", "SAFE", "RECOVER", "EXCURSION", "VERDICT", "PROMOTE", "STABLE",
                              "ROLLBACK", "SHADOW", "REJECT", "LOST", "RECONNECT", "HAM", "HANG"};
    return t < sizeof n / sizeof n[0] ? n[t] : "EVENT";
}

static int is_trigger(const canary_bb_rec_t *r)
{
    if (r->type != BB_REC_EVENT) return 0;
    switch (r->ev.type) {
    case CANARY_EV_ROLLBACK:
    case CANARY_EV_REJECT:
    case CANARY_EV_HAM:
    case CANARY_EV_HANG:
    case CANARY_EV_LOST: return 1;
    case CANARY_EV_SAFE: return r->ev.rule != 0;          /* blamed */
    case CANARY_EV_VERDICT: return (r->ev.bits & 3) == 1; /* GUILTY */
    default: return 0;
    }
}

/* Keep only the newest MAX_EVENT_DUMPS event dumps (names start with the seq). */
static void prune(void)
{
    char path[PATH_MAX + 64];
    snprintf(path, sizeof path, "%s/bb", g_dir);
    DIR *d = opendir(path);
    if (!d) return;
    unsigned long long seqs[256];
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && n < 256) {
        unsigned long long s;
        if (sscanf(e->d_name, "%llu_", &s) == 1 && strstr(e->d_name, ".bin")) seqs[n++] = s;
    }
    closedir(d);
    if (n <= MAX_EVENT_DUMPS) return;
    /* drop the oldest n - MAX: selection by repeated minimum (n is small) */
    for (int k = 0; k < n - MAX_EVENT_DUMPS; k++) {
        int mi = 0;
        for (int i = 1; i < n; i++)
            if (seqs[i] < seqs[mi]) mi = i;
        d = opendir(path);
        if (!d) return;
        char pre[32];
        snprintf(pre, sizeof pre, "%llu_", seqs[mi]);
        while ((e = readdir(d)) != NULL) {
            if (strncmp(e->d_name, pre, strlen(pre)) == 0) {
                char f[PATH_MAX + 320];
                snprintf(f, sizeof f, "%s/%s", path, e->d_name);
                unlink(f);
            }
        }
        closedir(d);
        seqs[mi] = ~0ULL;
    }
}

/* Write records [from, to) to <dir>/bb/<name>.bin. Returns the count written. */
static int dump(const canary_bb_t *bb, uint64_t from, uint64_t to, const char *name, const char *reason)
{
    if (to <= from) return 0;
    if (to - from > MAX_WINDOW) from = to - MAX_WINDOW;
    uint32_t n = 0;
    uint64_t first = from;
    for (uint64_t s = from; s < to; s++) {
        if (bb_read(bb, s, &g_buf[n]) == 0) {
            if (n == 0) first = s;
            n++;
        } else if (n > 0) {
            break; /* keep the dump contiguous */
        } else {
            /* not readable yet and nothing collected: try the next record (MISRA 15.7) */
        }
    }
    if (n == 0) return 0;
    canary_bb_dump_t h;
    memset(&h, 0, sizeof h);
    h.magic = BB_DUMP_MAGIC;
    h.version = BB_VERSION;
    h.rec_size = sizeof(canary_bb_rec_t);
    h.count = n;
    h.first_seq = first;
    h.t_ns = rt_now_ns();
    snprintf(h.reason, sizeof h.reason, "%s", reason);
    memcpy(h.genesis, bb->genesis, 32);
    char tmp[PATH_MAX + 96], fin[PATH_MAX + 96];
    snprintf(tmp, sizeof tmp, "%s/bb/.tmp.bin", g_dir);
    snprintf(fin, sizeof fin, "%s/bb/%s.bin", g_dir, name);
    /* 0600 from the start (not chmod afterwards): only root reads a dump */
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    FILE *f = fd == -1 ? NULL : fdopen(fd, "wb");
    if (!f) {
        if (fd != -1) close(fd);
        LOGE("blackbox: %s: %s", tmp, strerror(errno));
        return 0;
    }
    int ok = fwrite(&h, sizeof h, 1, f) == 1 && fwrite(g_buf, sizeof g_buf[0], n, f) == n;
    /* on disk before the rename publishes it: a dump that exists is complete,
     * also after a power cut (qnx6 is power-safe; the data still needs fsync) */
    ok = ok && fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = (fclose(f) == 0) && ok;
    if (!ok || rename(tmp, fin) != 0) {
        LOGE("blackbox: writing %s failed: %s", fin, strerror(errno));
        unlink(tmp);
        return 0;
    }
    return (int)n;
}

int main(int argc, char **argv)
{
    int opt;
    g_dir[0] = '\0';
    while ((opt = getopt(argc, argv, "d:")) != -1)
        if (opt == 'd') snprintf(g_dir, sizeof g_dir, "%s", optarg);
    if (!g_dir[0]) {
        char self[PATH_MAX];
        if (realpath(argv[0], self) == NULL) snprintf(self, sizeof self, "/data/canary/bin/blackbox");
        char *p = strrchr(self, '/');
        if (p) *p = '\0';
        p = strrchr(self, '/');
        if (p) *p = '\0';
        snprintf(g_dir, sizeof g_dir, "%s", self);
    }
    char bbdir[PATH_MAX + 8];
    snprintf(bbdir, sizeof bbdir, "%s/bb", g_dir);
    mkdir(bbdir, 0700);
    chmod(bbdir, 0700); /* also if it existed: only root lists or reads the dumps */
    log_init("blackbox");
    volatile int *stop = rt_install_stop_handler();
    int r = rt_set_fifo(CANARY_PRIO_BLACKBOX);
    if (r != 0) fprintf(stderr, "blackbox: SCHED_FIFO %d: %s\n", CANARY_PRIO_BLACKBOX, strerror(r));
    int chid = ChannelCreate(_NTO_CHF_PRIVATE);
    timer_t tid;
    int tcoid;
    if (chid == -1 || rt_periodic_pulse_timer(chid, PULSE, CANARY_PRIO_BLACKBOX, POLL_MS * 1000000ULL, &tid, &tcoid)) {
        fprintf(stderr, "blackbox: timer: %s\n", strerror(errno));
        return 1;
    }
    fprintf(stderr, "blackbox: running (prio %d), dumps in %s\n", CANARY_PRIO_BLACKBOX, bbdir);
    /* anchors go to the telemetry host, never blocking (MSG_DONTWAIT) */
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof dst);
    dst.sin_family = AF_INET;
    dst.sin_port = htons(CANARY_TELEMETRY_PORT);
    inet_pton(AF_INET, CANARY_TELEMETRY_HOST, &dst.sin_addr);
    uint64_t anchor_t = rt_now_ns(), anchor_seq = 0;

    const canary_bb_t *bb = NULL;
    uint64_t seen = 0, last_head = 0, head_t = rt_now_ns(), periodic_t = rt_now_ns();
    int moving = 0;
    uint64_t lost_head = UINT64_MAX; /* head when the last supervisor-lost dump was written */
    uint64_t pend_from = 0, pend_until = 0, pend_seq = 0; /* pending event dump */
    char pend_name[64] = "";
    unsigned long dumps = 0;
    while (!*stop) {
        struct _pulse p;
        if (MsgReceivePulse(chid, &p, sizeof p, NULL) == -1) continue;
        if (bb == NULL) {
            const void *m = ipc_shm_open_ro_size(CANARY_SHM_BB, BB_SHM_SIZE(BB_RECORDS));
            if (m && bb_valid(m, BB_RECORDS)) {
                bb = m;
                seen = atomic_load(&((canary_bb_t *)m)->head);
                last_head = seen;
                LOGI("blackbox: attached to %s at seq %llu", CANARY_SHM_BB, (unsigned long long)seen);
            }
            continue;
        }
        const uint64_t now = rt_now_ns();
        const uint64_t head = atomic_load(&((canary_bb_t *)bb)->head);
        if (head != last_head) {
            last_head = head;
            head_t = now;
            moving = 1;
        }
        /* scan the new records for triggers */
        if (head - seen > bb->n) seen = head - bb->n;
        for (; seen < head; seen++) {
            canary_bb_rec_t rec;
            if (bb_read(bb, seen, &rec) != 0) continue;
            if (rec.type == BB_REC_START && rec.viol == BB_START_RESTARTED && seen != lost_head) {
                /* HAM restarted a supervisor that died: the same dump as a lost ring,
                 * up to and including the restart record */
                char name[64];
                snprintf(name, sizeof name, "%llu_supervisor-lost", (unsigned long long)seen);
                int n = dump(bb, seen + 1 > LAST_RECORDS ? seen + 1 - LAST_RECORDS : 0, seen + 1, name,
                             "supervisor-lost");
                LOGW("blackbox: supervisor restarted by HAM at seq %llu: dumped the last %d records to %s.bin",
                     (unsigned long long)seen, n, name);
                dumps++;
                prune();
                continue;
            }
            if (!is_trigger(&rec)) continue;
            if (pend_until == 0) {
                pend_from = seen > PRE_RECORDS ? seen - PRE_RECORDS : 0;
                pend_seq = seen;
                snprintf(pend_name, sizeof pend_name, "%llu_%s_%s", (unsigned long long)seen, ev_name(rec.ev.type),
                         rec.ev.ver[0] ? rec.ev.ver : "-");
            }
            pend_until = seen + POST_RECORDS; /* a later trigger extends the window */
            LOGI("blackbox: trigger %s %s at seq %llu (tick %llu)", ev_name(rec.ev.type), rec.ev.ver,
                 (unsigned long long)seen, (unsigned long long)rec.tick);
        }
        int lost = moving && now - head_t > (uint64_t)LOST_MS * 1000000ULL;
        if (pend_until && (head >= pend_until || lost)) {
            char reason[24];
            snprintf(reason, sizeof reason, "event:%s", strchr(pend_name, '_') + 1);
            int n = dump(bb, pend_from, head < pend_until ? head : pend_until, pend_name, reason);
            LOGI("blackbox: event dump %s: %d records from seq %llu (trigger %llu)", pend_name, n,
                 (unsigned long long)pend_from, (unsigned long long)pend_seq);
            dumps++;
            pend_until = 0;
            prune();
        }
        if (lost) {
            char name[64];
            snprintf(name, sizeof name, "%llu_supervisor-lost", (unsigned long long)head);
            int n = dump(bb, head > LAST_RECORDS ? head - LAST_RECORDS : 0, head, name, "supervisor-lost");
            LOGW("blackbox: the ring stopped at seq %llu for %d ms: dumped the last %d records to %s.bin",
                 (unsigned long long)head, LOST_MS, n, name);
            moving = 0; /* once per stop; a restarted supervisor sets it moving again */
            lost_head = head; /* its START record is already covered by this dump's reason */
            dumps++;
            prune();
        }
        if (now - anchor_t > (uint64_t)ANCHOR_MS * 1000000ULL && head > 0 && head - 1 != anchor_seq) {
            anchor_t = now;
            canary_bb_rec_t rec;
            if (bb_read(bb, head - 1, &rec) == 0) {
                char hex[65];
                for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", rec.hash[i]);
                anchor_seq = rec.seq;
                LOGI("blackbox: anchor seq %llu hash %s", (unsigned long long)rec.seq, hex);
                char line[160];
                int n = snprintf(line, sizeof line, "CNRYA seq=%llu tick=%llu t_ns=%llu hash=%s\n",
                                 (unsigned long long)rec.seq, (unsigned long long)rec.tick,
                                 (unsigned long long)rec.t_ns, hex);
                if (sock != -1 && n > 0) sendto(sock, line, (size_t)n, MSG_DONTWAIT, (struct sockaddr *)&dst, sizeof dst);
            }
        }
        if (now - periodic_t > (uint64_t)PERIODIC_MS * 1000000ULL && moving) {
            periodic_t = now;
            dump(bb, head > LAST_RECORDS ? head - LAST_RECORDS : 0, head, "latest", "periodic");
        }
    }
    /* stopping (SIGTERM): write what is pending instead of losing it, e.g. a
     * rollback seen less than 5 s ago, and a last latest.bin */
    if (bb) {
        const uint64_t head = atomic_load(&((canary_bb_t *)bb)->head);
        if (pend_until) {
            char reason[24];
            snprintf(reason, sizeof reason, "event:%s", strchr(pend_name, '_') + 1);
            int n = dump(bb, pend_from, head < pend_until ? head : pend_until, pend_name, reason);
            LOGI("blackbox: stopping: pending event dump %s written early (%d records)", pend_name, n);
            dumps++;
        }
        dump(bb, head > LAST_RECORDS ? head - LAST_RECORDS : 0, head, "latest", "stop");
    }
    timer_delete(tid);
    LOGI("blackbox: stopped after %lu dumps", dumps);
    return 0;
}
