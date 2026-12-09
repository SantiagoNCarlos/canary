/*
 * ipc.c - see ipc.h.
 *
 * QNX APIs used here (verified against the QNX SDP 8.0 docs):
 *  - ChannelCreate() flags (_NTO_CHF_DISCONNECT, _NTO_CHF_COID_DISCONNECT,
 *    _NTO_CHF_UNBLOCK, _NTO_CHF_FIXED_PRIORITY):
 *    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/channelcreate.html
 *  - dispatch_create_channel() "if you wanted non-default channel flags" for name_attach():
 *    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/d/dispatch_create_channel.html
 *  - name_attach() / name_open(); name_attach(NULL,...) creates the channel with
 *    _NTO_CHF_COID_DISCONNECT | _NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT, and its
 *    example rejects system messages (type <= _IO_MAX) with ENOSYS:
 *    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/n/name_attach.html
 *  - TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, ...):
 *    one-shot, NULL notify = SIGEV_UNBLOCK, the call fails with ETIMEDOUT. NOTE: it does
 *    NOT unblock a REPLY-blocked client if the server's channel has _NTO_CHF_UNBLOCK
 *    (the kernel sends the server an unblock pulse instead and waits for its reply):
 *    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/timertimeout.html
 *  - ConnectClientInfo() (the sender's credentials, from the scoid in the
 *    _msg_info that MsgReceive() fills): ISO-2 client check:
 *    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/connectclientinfo.html
 *  - shm_open / ftruncate / mmap:
 *    https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/s/shm_open.html
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include "ipc.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/iomsg.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <string.h>
#include <unistd.h>

#include "canary_msg.h"
#include "log.h"

int ipc_server_attach(const char *name, unsigned chflags, name_attach_t **out)
{
    int chid = ChannelCreate(chflags);
    if (chid == -1) {
        return -1;
    }
    dispatch_t *dpp = dispatch_create_channel(chid, 0);
    if (dpp == NULL) {
        ChannelDestroy(chid);
        return -1;
    }
    name_attach_t *att = name_attach(dpp, name, 0);
    if (att == NULL) {
        int e = errno;
        dispatch_destroy(dpp);
        ChannelDestroy(chid);
        errno = e;
        return -1;
    }
    *out = att;
    return chid;
}

int ipc_handle_system(rcvid_t rcvid, ipc_rxbuf_t *msg)
{
    if (rcvid == 0) {
        if (msg->pulse.code == _PULSE_CODE_DISCONNECT) {
            ConnectDetach(msg->pulse.scoid);
            return 1;
        }
        if (msg->pulse.code == _PULSE_CODE_UNBLOCK || msg->pulse.code == _PULSE_CODE_COIDDEATH ||
            msg->pulse.code == _PULSE_CODE_THREADDEATH) {
            return 1;
        }
        return 0; /* application pulse (e.g. a timer) */
    }
    if (msg->type == _IO_CONNECT) {
        /* a connect message (e.g. open() of the /dev/name/local path) from a client already checked */
        MsgReply(rcvid, EOK, NULL, 0);
        return 1;
    }
    if (msg->type <= _IO_MAX) {
        MsgError(rcvid, ENOSYS);
        return 1;
    }
    return 0;
}

int ipc_client_ok(const struct _msg_info *info, const char *server)
{
    static pid_t last_pid = -1;
    static unsigned denied;
    struct _client_info ci;
    if (ConnectClientInfo(info->scoid, &ci, 0) == -1) {
        LOGW("%s: refused a message from pid %d: no client info (%s)", server, (int)info->pid, strerror(errno));
        return 0;
    }
    if (ci.cred.euid == 0) return 1;
    denied++;
    if (info->pid != last_pid || denied % 100u == 1u) {
        LOGW("%s: refused pid %d (uid %d, euid %d): not a legitimate client (ISO-2), %u refused so far", server,
             (int)info->pid, (int)ci.cred.ruid, (int)ci.cred.euid, denied);
        last_pid = info->pid;
    }
    return 0;
}

long ipc_send_deadline(int coid, const void *smsg, size_t sbytes,
                       void *rmsg, size_t rbytes, uint64_t deadline_ns)
{
    uint64_t t = deadline_ns;
    /* Arm the one-shot timeout immediately before the blocking call. */
    if (TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &t, NULL) == -1) {
        return -1;
    }
    return MsgSend(coid, smsg, sbytes, rmsg, rbytes);
}

canary_shm_t *ipc_shm_create(const char *name)
{
    int fd = shm_open(name, O_RDWR | O_CREAT, 0644);
    if (fd == -1) {
        return NULL;
    }
    if (ftruncate(fd, (off_t)sizeof(canary_shm_t)) == -1) {
        close(fd);
        return NULL;
    }
    void *p = mmap(NULL, sizeof(canary_shm_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) {
        return NULL;
    }
    canary_shm_t *s = p;
    s->magic = CANARY_SHM_MAGIC;
    return s;
}

const canary_shm_t *ipc_shm_open_ro(const char *name)
{
    int fd = shm_open(name, O_RDONLY, 0);
    if (fd == -1) {
        return NULL;
    }
    void *p = mmap(NULL, sizeof(canary_shm_t), PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    return p == MAP_FAILED ? NULL : (const canary_shm_t *)p;
}

void ipc_shm_close_ro(const canary_shm_t *s)
{
    munmap((void *)(uintptr_t)s, sizeof(canary_shm_t));
}

int ipc_sup_cmd(uint16_t cmd, const char *ver)
{
    canary_sup_cmd_t c;
    memset(&c, 0, sizeof c);
    c.type = CANARY_MSG_SUP_CMD;
    c.cmd = cmd;
    if (ver) {
        size_t n = strnlen(ver, sizeof c.ver - 1);
        memcpy(c.ver, ver, n);
    }
    int coid = name_open(CANARY_NAME_SUPERVISOR, 0);
    if (coid == -1) return errno;
    canary_status_rep_t rep;
    int e = 0;
    if (ipc_send_deadline(coid, &c, sizeof c, &rep, sizeof rep, 100000000ULL) == -1) {
        e = errno;
    } else {
        e = rep.status;
    }
    name_close(coid);
    return e;
}

void *ipc_shm_create_size(const char *name, size_t size, mode_t mode, int *created)
{
    int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, mode);
    *created = fd != -1;
    if (fd == -1) fd = shm_open(name, O_RDWR, mode);
    if (fd == -1) return NULL;
    if (fchmod(fd, mode) == -1) { /* an older object may have wider permissions */
        close(fd);
        return NULL;
    }
    struct stat st;
    if (fstat(fd, &st) == -1 || (st.st_size < (off_t)size && ftruncate(fd, (off_t)size) == -1)) {
        close(fd);
        return NULL;
    }
    if (st.st_size < (off_t)size) *created = 1;
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    return p == MAP_FAILED ? NULL : p;
}

const void *ipc_shm_open_ro_size(const char *name, size_t size)
{
    int fd = shm_open(name, O_RDONLY, 0);
    if (fd == -1) return NULL;
    struct stat st;
    if (fstat(fd, &st) == -1 || st.st_size < (off_t)size) {
        close(fd);
        return NULL;
    }
    void *p = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    return p == MAP_FAILED ? NULL : p;
}

/* ConnectServerInfo(): kernel call, no message to the server.
 *   https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/connectserverinfo.html */
int ipc_coid_pid(int coid)
{
    struct _server_info info;
    if (coid == -1 || ConnectServerInfo(0, coid, &info) != coid) return -1;
    return (int)info.pid;
}
