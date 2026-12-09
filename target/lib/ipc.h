/*
 * ipc.h - QNX message-passing and shared-memory helpers for Canary.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef CANARY_IPC_H
#define CANARY_IPC_H

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "canary_shm.h"

/* Generic receive buffer: every message starts with a 16-bit type. */
typedef union {
    uint16_t type;
    struct _pulse pulse;
    uint8_t raw[256];
} ipc_rxbuf_t;

/*
 * Register `name` under /dev/name/local/ on a channel created with exactly
 * `chflags` (see ChannelCreate). Unlike name_attach(NULL, ...), this lets the
 * caller leave out _NTO_CHF_UNBLOCK (so a client's TimerTimeout can always
 * unblock it, even if this server hangs after receiving) and add
 * _NTO_CHF_FIXED_PRIORITY (no priority inheritance). Returns the chid or -1.
 */
int ipc_server_attach(const char *name, unsigned chflags, name_attach_t **out);

/*
 * Handle the bookkeeping messages every name_attach() server receives:
 * _PULSE_CODE_DISCONNECT pulses, _IO_CONNECT from name_open() and any other
 * system message (<= _IO_MAX, rejected with ENOSYS).
 * Returns 1 if the message was consumed, 0 if the caller must handle it.
 */
int ipc_handle_system(rcvid_t rcvid, ipc_rxbuf_t *msg);

/*
 * MsgSend with a deadline covering both the SEND and REPLY blocked states.
 * Returns MsgSend()'s result; on failure -1 with errno (ETIMEDOUT when the
 * deadline expired, ESRCH/EBADF when the server is gone).
 */
/* ISO-2: every Canary server accepts only its legitimate clients. The trusted
 * side (supervisor, ctrl_safe, actuator_drv, plant_sim, model_mgr, tools) runs
 * as root; ctrl_ai runs as iso.uid (it drops before reading its model). So a
 * message is accepted only if the kernel says its sender's effective uid is 0
 * (ConnectClientInfo() on the _msg_info from MsgReceive()). Returns 1 if the
 * sender is legitimate; otherwise logs it (rate-limited) and returns 0: the
 * caller answers MsgError(rcvid, EPERM). Pulses (rcvid 0) are not checked:
 * pulsing a channel of another uid needs PROCMGR_AID_CONNECTION, which ctrl_ai
 * has denied and locked. */
int ipc_client_ok(const struct _msg_info *info, const char *server);

/* Review R15: a message shorter than the structure it claims to be is refused
 * (MsgError EBADMSG) instead of being parsed with stale bytes of the receive
 * buffer. Returns 1 if it was refused. */
static inline int ipc_refuse_short(rcvid_t rcvid, const struct _msg_info *info, size_t need)
{
    if (info->msglen >= (ssize_t)need) return 0;
    MsgError(rcvid, EBADMSG);
    return 1;
}

long ipc_send_deadline(int coid, const void *smsg, size_t sbytes,
                       void *rmsg, size_t rbytes, uint64_t deadline_ns);

/* Create (or reuse) a shared-memory object of one canary_shm_t, read-write. */
canary_shm_t *ipc_shm_create(const char *name);

/* Map an existing shared-memory object read-only. NULL if absent. */
const canary_shm_t *ipc_shm_open_ro(const char *name);

/*
 * Send a lifecycle command (enum canary_sup_cmd) to canary/supervisor, with a
 * 100 ms deadline. Returns 0, or an errno (from the call or the supervisor's
 * reply status: EINVAL bad version, EBUSY a shadow request is pending,
 * ENOENT nothing to roll back).
 */
int ipc_sup_cmd(uint16_t cmd, const char *ver);

/* Create (or reuse) a shared-memory object of `size` bytes, read-write, with
 * permissions `mode` (enforced with fchmod() if it already existed).
 * *created = 1 if it did not exist before. */
void *ipc_shm_create_size(const char *name, size_t size, mode_t mode, int *created);

/* Map an existing shared-memory object of `size` bytes read-only. NULL if absent. */
const void *ipc_shm_open_ro_size(const char *name, size_t size);

/* pid of the process serving connection coid, from the kernel (no message is
 * sent, so it works on a hung server). -1 if unknown. */
int ipc_coid_pid(int coid);

/* Unmap a mapping from ipc_shm_open_ro(). */
void ipc_shm_close_ro(const canary_shm_t *s);

#endif /* CANARY_IPC_H */
