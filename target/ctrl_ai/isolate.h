/* Isolation of a ctrl_ai instance (ISO-1), see isolate.c.
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0 */
#ifndef CANARY_ISOLATE_H
#define CANARY_ISOLATE_H

#include <sys/types.h>

/* Step 1, first thing: RLIMIT_AS, RLIMIT_CORE = 0, RLIMIT_NOFILE for the
 * start-up (stdio + the model file; no HAM connection). 0 or errno. */
int iso_limits(void);

/* Step 2, after name_attach(): if root (never in a normal start: model_mgr and
 * HAM's canary_exec already set the uid), setgroups(0) -> setgid(gid) ->
 * setuid(uid); then, in every case, checks (exactly uid/gid,
 * no supplementary group, no way back to root) and every ability denied and
 * locked in both domains. 0 or errno. */
int iso_drop(uid_t uid, gid_t gid);

/* Which check of iso_drop() failed. */
const char *iso_why(void);

/* Step 3, unprivileged, after the model is loaded: FD_CLOEXEC on every open
 * fd, no free slot, RLIMIT_NOFILE lowered to exactly the fds in use. 0 or errno. */
int iso_seal_fds(void);

/* ctrl_ai -T: probe the isolation from inside the process and print one
 * PASS / FAIL / GAP line per check. Returns the number of FAIL lines. */
int iso_selftest(int started_as_root);

#endif /* CANARY_ISOLATE_H */
