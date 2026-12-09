/*
 * canary_exec - start a program with a fixed, minimal identity (ISO-1).
 *
 *   canary_exec [-t sectype] [-u uid:gid] [-a as_mb] [-n nofile] [-c] <absolute path> [args...]
 *
 * In this order, then execv():
 *   1. supplementary groups cleared (as root); a non-root caller must already
 *      have none other than its own gid
 *   2. -u: if root, setgid(gid) then setuid(uid); the real and effective ids
 *      must end up exactly uid:gid
 *   3. -t: if a security policy is in force, switch to that security type
 *      (secpol_transition_type(..., SECPOL_TYPE_NAME)); refuse to run if it
 *      fails. Without a policy (ENOTSUP) nothing happens (ISO-3).
 *      It comes after the uid change on purpose: under a policy, abilities
 *      belong to the type, not to uid 0, and canary_ai_t has none, so after
 *      the switch setgid/setuid would be refused.
 *      <secpol/secpol.h>; https://www.qnx.com/developers/docs/8.0/com.qnx.doc.security.system/topic/manual/libsecpol_api.html
 *   4. root must not come back (setuid(0) must fail). Under a policy this
 *      holds only for a type without the setuid ability, such as canary_ai_t:
 *      an unrestricted type keeps it after the uid change, and then
 *      canary_exec refuses to run.
 *   5. limits: -a RLIMIT_AS in MB, -n RLIMIT_NOFILE, -c RLIMIT_CORE = 0
 *
 * Uses:
 *   - HAM's restart line for a ctrl_ai (model_mgr, ham_ext.c): whatever
 *     credentials HAM spawns it with, the model process never runs as root,
 *     not even for its first instruction (its own drop stays as a second line)
 *   - starting HAM itself without supplementary groups (without -u): HAM's
 *     restarts inherit its group list
 * On failure it waits 1 s before exiting, so a HAM restart loop cannot spin.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/resource.h>
#include <secpol/secpol.h>

static int fail(const char *what)
{
    fprintf(stderr, "canary_exec: %s: %s\n", what, strerror(errno ? errno : EPERM));
    sleep(1);
    return 1;
}

static int limit(int res, unsigned long v)
{
    struct rlimit rl = {(rlim_t)v, (rlim_t)v};
    return setrlimit(res, &rl);
}

int main(int argc, char **argv)
{
    unsigned u = 0, gg = 0;
    uid_t uid = 0;
    gid_t gid = 0;
    int set_id = 0, core0 = 0, opt;
    unsigned long as_mb = 0, nofile = 0;
    const char *sectype = NULL;
    while ((opt = getopt(argc, argv, "+t:u:a:n:c")) != -1) {
        if (opt == 't') {
            sectype = optarg;
        } else if (opt == 'u') {
            if (sscanf(optarg, "%u:%u", &u, &gg) != 2 || u == 0) {
                fprintf(stderr, "canary_exec: -u needs <uid>:<gid> with uid != 0\n");
                return 2;
            }
            uid = (uid_t)u;
            gid = (gid_t)gg;
            set_id = 1;
        } else if (opt == 'a') {
            as_mb = strtoul(optarg, NULL, 0);
        } else if (opt == 'n') {
            nofile = strtoul(optarg, NULL, 0);
        } else if (opt == 'c') {
            core0 = 1;
        } else {
            return 2;
        }
    }
    if (optind >= argc || argv[optind][0] != '/') {
        fprintf(stderr, "usage: canary_exec [-t sectype] [-u uid:gid] [-a as_mb] [-n nofile] [-c] <absolute path> [args...]\n");
        return 2;
    }
    errno = 0;
    if (geteuid() == 0) {
        if (setgroups(0, NULL) == -1) return fail("setgroups");
        if (set_id && (setgid(gid) == -1 || setuid(uid) == -1)) return fail("setgid/setuid");
    }
    gid_t g[16];
    int n = getgroups(16, g);
    for (int i = 0; i < n; i++)
        if (!set_id || g[i] != gid) {
            errno = EPERM;
            return fail("a supplementary group is left");
        }
    if (set_id) {
        if (getuid() != uid || geteuid() != uid || getgid() != gid || getegid() != gid) {
            errno = EPERM;
            return fail("wrong uid/gid");
        }
    }
    errno = 0;
    if (sectype && secpol_transition_type(NULL, sectype, SECPOL_TYPE_NAME) == -1 && errno != ENOTSUP)
        return fail("security type (-t)");
    if (set_id) {
        if (setuid(0) != -1 || geteuid() == 0) {
            errno = EPERM;
            return fail("root can be regained");
        }
    }
    if (as_mb && limit(RLIMIT_AS, as_mb * 1024ul * 1024ul) == -1) return fail("RLIMIT_AS");
    if (nofile && limit(RLIMIT_NOFILE, nofile) == -1) return fail("RLIMIT_NOFILE");
    if (core0 && limit(RLIMIT_CORE, 0) == -1) return fail("RLIMIT_CORE");
    execv(argv[optind], argv + optind);
    return fail(argv[optind]);
}
